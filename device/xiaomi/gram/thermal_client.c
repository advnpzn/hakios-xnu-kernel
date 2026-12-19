/* 24B119 thermalmonitord reads temperatures by key in hundredths C.
 * Only the sensor acquisition method is bridged. The stock health check,
 * its mask, plausibility filters, policy and check-ins remain the daemon's. */
#include <CoreFoundation/CoreFoundation.h>
#include <objc/runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

struct sample {
	uint64_t die_at, board_at;
	int32_t tenths[6];
};
static const char *const keys[] = { "Tc0x", "Tg2x", "TG0B", "TN0n", "TQUT", "TLCD" };
typedef int (*read_fn)(id, SEL, CFStringRef);
typedef CFDictionaryRef (*poll_fn)(id, SEL);
typedef _Bool (*valid_fn)(id, SEL, CFStringRef, int);
static read_fn original;
static poll_fn poll_original;
static valid_fn validate;
static SEL validity;

static int
read_sample(struct sample *sample)
{
	size_t size = sizeof(*sample);
	return !sysctlbyname("hw.thermal.board", sample, &size, NULL, 0) &&
	    size == sizeof(*sample) && sample->die_at && sample->board_at;
}

/* The periodic path does not call temperatureForKey:.  It looks up the
 * per-poll HID dictionary by matchName.  Never retain old samples when a
 * sensor drops out. The daemon owns the original dict, so copy it. */
static CFDictionaryRef
poll_sensors(id self, SEL selector)
{
	CFDictionaryRef hid = poll_original(self, selector);
	struct sample sample;
	if (!read_sample(&sample)) return hid;
	CFMutableDictionaryRef values = hid ?
	    CFDictionaryCreateMutableCopy(NULL, 0, hid) :
	    CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	        &kCFTypeDictionaryValueCallBacks);
	if (!values) return hid;
	for (unsigned i = 0; i != sizeof(keys) / sizeof(keys[0]); ++i) {
		if (sample.tenths[i] == -2730) continue;
		CFStringRef key = CFStringCreateWithCString(NULL, keys[i], kCFStringEncodingASCII);
		if (!key) continue;
		int value = sample.tenths[i] * 10;
		if (validate(self, validity, key, value)) {
			CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &value);
			if (number) {
				CFDictionarySetValue(values, key, number);
				CFRelease(number);
			}
		}
		CFRelease(key);
	}
	return (CFDictionaryRef)CFAutorelease(values);
}

static int
temperature(id self, SEL selector, CFStringRef key)
{
	static unsigned reports;
	char name[8];
	if (key && CFStringGetCString(key, name, sizeof(name), kCFStringEncodingASCII)) {
		for (unsigned i = 0; i != sizeof(keys) / sizeof(keys[0]); ++i) {
			if (strcmp(keys[i], name)) continue;
			struct sample sample;
			int value = INT16_MIN;
			if (read_sample(&sample) && sample.tenths[i] != -2730) {
				value = sample.tenths[i] * 10;
			}
			if (__atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 12) {
				fprintf(stderr, "gram-thermal: %s %d hundredths C\n", name, value);
			}
			return value;
		}
	}
	return original(self, selector, key);
}

__attribute__((constructor)) static void
start(void)
{
	Class cls = objc_lookUpClass("HidSensors");
	Method method = cls ? class_getInstanceMethod(cls, sel_registerName("temperatureForKey:")) : NULL;
	validity = sel_registerName("isTempSensorDataValid:value:");
	Method valid = cls ? class_getInstanceMethod(cls, validity) : NULL;
	Method poll = cls ? class_getInstanceMethod(cls, sel_registerName("getHIDSensorDict")) : NULL;
	const char *encoding = method ? method_getTypeEncoding(method) : NULL;
	if (!encoding || strcmp(encoding, "i24@0:8^{__CFString=}16") ||
	    !valid || strcmp(method_getTypeEncoding(valid), "B28@0:8^{__CFString=}16i24") ||
	    !poll || strcmp(method_getTypeEncoding(poll), "^{__CFDictionary=}16@0:8")) {
		fprintf(stderr, "gram-thermal: unsupported temperature reader\n");
		return;
	}
	original = (read_fn)method_getImplementation(method);
	validate = (valid_fn)method_getImplementation(valid);
	poll_original = (poll_fn)method_getImplementation(poll);
	method_setImplementation(method, (IMP)temperature);
	method_setImplementation(poll, (IMP)poll_sensors);
	fprintf(stderr, "gram-thermal: reading TSENS and PM6150 temperatures\n");
}
