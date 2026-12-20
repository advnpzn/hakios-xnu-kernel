/*
 * Darwin input client for boards with a native display and physical keys.
 * Loaded only into backboardd. No job scripts, tap-to-key conversion,
 * motion services or changes to the system's display or idle policies.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "board/input.h"

/* The loader preserves dtouch: through shutdown. Do not log coordinates,
 * button identities, pointer values or a stream of events. */
static void
say(const char *format, ...)
{
	char line[192] = "dtouch: ";
	const size_t prefix = sizeof("dtouch: ") - 1;
	va_list ap;

	va_start(ap, format);
	int n = vsnprintf(line + prefix, sizeof(line) - prefix, format, ap);
	va_end(ap);
	if (n < 0) return;
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	write(fd >= 0 ? fd : STDERR_FILENO, line, strnlen(line, sizeof(line)));
	if (fd >= 0) close(fd);
}

#include "hid_panel.h"

/* The dispatch queue owns HID callbacks. Keep each refcon and its fixed
 * properties alive for the service lifetime. A delayed callback from a
 * removed service must not acknowledge its replacement. */
struct input_service {
	CFDictionaryRef properties;
	IOHIDServiceClientRef opened;
};

static struct input_service panel, keys;
static int touch_mode;

static CFTypeRef
property(void *target, void *context, IOHIDServiceClientRef service, CFStringRef key)
{
	(void)target;
	(void)service;
	const struct input_service *s = context;
	CFTypeRef value = key ? CFDictionaryGetValue(s->properties, key) : NULL;
	return value ? CFRetain(value) : NULL;
}

static Boolean
setting(void *target, void *context, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value)
{
	(void)target;
	struct input_service *s = context;
	if (!key || !value) return false;
	if (CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) && CFGetTypeID(value) == CFBooleanGetTypeID()) {
		if (CFBooleanGetValue(value)) {
			__atomic_store_n(&s->opened, service, __ATOMIC_RELEASE);
		} else {
			__atomic_compare_exchange_n(&s->opened, &service, NULL, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
		}
	} else if (s == &panel && CFEqual(key, CFSTR("TouchDetectionMode")) && CFGetTypeID(value) == CFNumberGetTypeID()) {
		int mode;
		if (CFNumberGetValue(value, kCFNumberIntType, &mode) &&
		    __atomic_exchange_n(&touch_mode, mode, __ATOMIC_RELAXED) != mode) {
			say("detection mode %#x\n", mode);
		}
	}
	return true;
}

static void
notification(void *target, void *context, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef values)
{
	(void)target;
	(void)context;
	(void)service;
	(void)type;
	(void)values;
}

static const struct virtual_service_callbacks callbacks = {
	.version = 2, .notification = notification, .setProperty = setting, .copyProperty = property,
};

/* The HID server can replace its connection while it starts. The actual
 * DeviceOpenedByEventSystem callback, not elapsed time, confirms readiness. */
static IOHIDServiceClientRef
register_service(IOHIDEventSystemClientRef client, struct input_service *s)
{
	for (int attempt = 1; attempt <= 20; attempt++) {
		__atomic_store_n(&s->opened, NULL, __ATOMIC_RELEASE);
		IOHIDServiceClientRef service = IOHIDVirtualServiceClientCreateWithCallbacks(client,
		    s->properties, &callbacks, NULL, s);
		if (!service) break;
		for (int tenths = 0; tenths < 20; tenths++) {
			if (__atomic_load_n(&s->opened, __ATOMIC_ACQUIRE) == service) return service;
			usleep(100000);
		}
		IOHIDVirtualServiceClientRemove(service);
		CFRelease(service);
	}
	return NULL;
}

static void
consume(IOHIDServiceClientRef screen, IOHIDServiceClientRef buttons, const struct hakios_touch *batch,
    unsigned count, uint64_t since)
{
	static bool dispatched_touch, dispatched_key;
	const uint64_t skip = panel_superseded(batch, count, since);
	for (unsigned k = 0; k < count; k++) {
		const struct hakios_touch *t = &batch[k];
		if (t->time < since || (count <= PANEL_BATCH ? (skip >> k) & 1 : later_move(batch, k, count))) continue;
		if (t->type == HAKIOS_BUTTON_DOWN || t->type == HAKIOS_BUTTON_UP) {
			uint32_t usage = t->finger == HAKIOS_BUTTON_LOCK ? HID_USAGE_POWER :
			    t->finger == HAKIOS_BUTTON_VOLUME_UP ? HID_USAGE_VOLUME_UP :
			    t->finger == HAKIOS_BUTTON_VOLUME_DOWN ? HID_USAGE_VOLUME_DOWN : 0;
			if (!buttons || !usage) continue;
			IOHIDEventRef event = IOHIDEventCreateKeyboardEvent(NULL, t->time, HID_PAGE_CONSUMER,
			    usage, t->type == HAKIOS_BUTTON_DOWN, 0);
			if (!event) continue;
			IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
			Boolean sent = IOHIDVirtualServiceClientDispatchEvent(buttons, event);
			CFRelease(event);
			if (sent && !dispatched_key) {
				dispatched_key = true;
				say("first button dispatched\n");
			}
		} else if (t->type >= HAKIOS_TOUCH_DOWN && t->type <= HAKIOS_TOUCH_UP) {
			/* Off and wake-only modes take no new contacts. The physical
			 * side key remains available, including when the display sleeps. */
			int mode = __atomic_load_n(&touch_mode, __ATOMIC_RELAXED) & 0xff;
			if ((mode == 0xff || mode == 0xfe) && t->type != HAKIOS_TOUCH_UP) continue;
			/* Fingers that moved in the same hardware scan belong to
			 * one HID hand. Never span a key, landing, lift or timestamp.
			 * Preserve the final hand position and every changed child. */
			uint32_t moved = 0;
			while (count <= PANEL_BATCH && t->type == HAKIOS_TOUCH_MOVE && k + 1 < count && t->finger < MAX_FINGERS &&
			    fingers[t->finger].touching) {
				const struct hakios_touch *next = &batch[k + 1];
				if (next->type != HAKIOS_TOUCH_MOVE || next->time != t->time || next->finger >= MAX_FINGERS ||
				    !fingers[next->finger].touching || next->finger == t->finger ||
				    (moved & (1u << next->finger)) || ((skip >> (k + 1)) & 1)) break;
				fingers[t->finger].x = t->x / 65535.0;
				fingers[t->finger].y = t->y / 65535.0;
				moved |= 1u << t->finger;
				t = &batch[++k];
			}
			bool sent = moved ? send_position_changes(screen, t, moved) : send_touch(screen, t);
			if (sent && !dispatched_touch) {
				dispatched_touch = true;
				say("first digitizer event dispatched\n");
			}
		}
	}
}

static void *
input_thread(void *arg)
{
	(void)arg;
	pthread_setname_np("hakios input");
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	panel.properties = panel_properties("HakiOS touch screen", HID_PAGE_DIGITIZER, HID_USAGE_TOUCH_SCREEN, true);
	keys.properties = panel_properties("HakiOS buttons", HID_PAGE_CONSUMER, HID_USAGE_CONSUMER_CONTROL, false);
	int fd = open_touch_device();
	if (fd < 0) return NULL;
	say("queue open\n");
	sleep(3);
	const int types[] = { HID_CLIENT_SIMPLE, HID_CLIENT_RATE_CONTROLLED };
	IOHIDEventSystemClientRef client = NULL;
	dispatch_queue_t queue = dispatch_queue_create("hakios.input",
	    dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
	for (;;) {
		IOHIDServiceClientRef screen = NULL;
		for (unsigned i = 0; !screen && i < sizeof(types) / sizeof(types[0]); i++) {
			if (!client) {
				client = IOHIDEventSystemClientCreateWithType(NULL, types[i], NULL);
				if (!client) continue;
				IOHIDEventSystemClientScheduleWithDispatchQueue(client, queue);
			}
			screen = register_service(client, &panel);
			if (!screen) {
				CFRelease(client);
				client = NULL;
			}
		}
		if (!screen) {
			say("digitizer registration failed\n");
			close(fd);
			return NULL;
		}
		IOHIDServiceClientRef buttons = register_service(client, &keys);
		say("event server opened digitizer 1 buttons %u\n", buttons ? 1u : 0u);
		/* Ignore queued events from before the services were ready. */
		uint64_t since = mach_absolute_time();
		for (;;) {
			struct hakios_touch batch[PANEL_BATCH];
			ssize_t got = read(fd, batch, sizeof(batch));
			if (got < 0 && errno == EINTR) continue;
			if (got <= 0 || (size_t)got % sizeof(batch[0])) break;
			consume(screen, buttons, batch, (unsigned)((size_t)got / sizeof(batch[0])), since);
		}
		/* Reset service state after a lost input stream. Never replay a
		 * stale contact or manufacture a key to clear the previous one. */
		say("lost input stream, reopening\n");
		close(fd);
		IOHIDVirtualServiceClientRemove(screen);
		CFRelease(screen);
		if (buttons) {
			IOHIDVirtualServiceClientRemove(buttons);
			CFRelease(buttons);
		}
		memset(fingers, 0, sizeof(fingers));
		sleep(1);
		fd = open_touch_device();
		if (fd < 0) return NULL;
	}
}

__attribute__((constructor)) static void
input_start(void)
{
	if (strcmp(getprogname(), "backboardd")) return;
	pthread_t thread;
	if (pthread_create(&thread, NULL, input_thread, NULL) == 0) pthread_detach(thread);
	else say("reader unavailable\n");
}
