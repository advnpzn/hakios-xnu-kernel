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
static read_fn original;

static int
temperature(id self, SEL selector, CFStringRef key)
{
	static unsigned reports;
	char name[8];
	if (key && CFStringGetCString(key, name, sizeof(name), kCFStringEncodingASCII)) {
		for (unsigned i = 0; i != sizeof(keys) / sizeof(keys[0]); ++i) {
			if (strcmp(keys[i], name)) continue;
			struct sample sample;
			size_t bytes = sizeof(sample);
			int value = INT16_MIN;
			if (!sysctlbyname("hw.thermal.board", &sample, &bytes, NULL, 0) &&
			    bytes == sizeof(sample) && sample.die_at && sample.board_at &&
			    sample.tenths[i] != -2730) {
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
	const char *encoding = method ? method_getTypeEncoding(method) : NULL;
	if (!encoding || strcmp(encoding, "i24@0:8^{__CFString=}16")) {
		fprintf(stderr, "gram-thermal: unsupported temperature reader\n");
		return;
	}
	original = (read_fn)method_getImplementation(method);
	method_setImplementation(method, (IMP)temperature);
	fprintf(stderr, "gram-thermal: reading TSENS and PM6150 temperatures\n");
}
