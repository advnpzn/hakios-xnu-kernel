/* Exercise the same state and deadlines as the kernel's IOWatchdog. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/iokit/hakios_watchdog.h"

int
main(int argc, char **argv)
{
	struct hk_watchdog wd = { .period = 120 };
	const char a = 1, b = 2;
	uint8_t status[4] = {1, 1, 1, 1};
	uint64_t scalar = 4;
	if (argc == 1) {
		puts("bounds open selectors observe report panic malformed deadline restart pause stale overflow");
		return 0;
	}
	assert(argc == 2 && !hk_watchdog_fire(&wd, 500));
	assert(hk_watchdog_claim(&wd, &a, 10));
	assert(wd.deadline == 130 && !wd.checkins);
#define INVOKE(client, now, op) hk_watchdog_method(&wd, client, now, op, 0, 0, NULL, NULL)
	if (!strcmp(argv[1], "bounds")) {
		assert(!hk_watchdog_timeout_valid(0) && !hk_watchdog_timeout_valid(9));
		assert(hk_watchdog_timeout_valid(10) && hk_watchdog_timeout_valid(120));
		assert(hk_watchdog_timeout_valid(600) && !hk_watchdog_timeout_valid(601));
	} else if (!strcmp(argv[1], "open")) {
		assert(!hk_watchdog_claim(&wd, &a, 11) && !hk_watchdog_claim(&wd, &b, 12));
		hk_watchdog_release(&wd, &b);
		assert(INVOKE(&b, 20, HK_WD_CHECKIN) == HK_WD_NOT_OPEN);
		assert(INVOKE(NULL, 22, HK_WD_PAUSE) == HK_WD_NOT_OPEN);
		assert(wd.owner == &a && wd.deadline == 130);
	} else if (!strcmp(argv[1], "panic")) {
		assert(!hk_watchdog_escalate(&wd, &b, 2048, 0, 0));
		assert(!hk_watchdog_escalate(&wd, &a, 2047, 0, 0));
		assert(!hk_watchdog_escalate(&wd, &a, 2049, 0, 0));
		assert(!hk_watchdog_escalate(&wd, &a, 2048, 1, 0));
		assert(!hk_watchdog_escalate(&wd, &a, 2048, 0, 1));
		assert(hk_watchdog_escalate(&wd, &a, 2048, 0, 0));
		assert(wd.expired && !wd.checkins && wd.deadline == 130);
		assert(!hk_watchdog_escalate(&wd, &a, 2048, 0, 0));
		assert(INVOKE(&a, 40, HK_WD_CHECKIN) == HK_WD_TOO_LATE);
		assert(!hk_watchdog_fire(&wd, 131));
	} else if (!strcmp(argv[1], "observe")) {
		wd.observe_services = true;
		assert(hk_watchdog_method(&wd, &a, 31, 5, 1, 0, &scalar, NULL) == HK_WD_OK && scalar == 1);
		assert(!wd.checkins && wd.deadline == 130 && !wd.paused);
		assert(hk_watchdog_method(&wd, &b, 32, 5, 1, 0, &scalar, NULL) == HK_WD_NOT_OPEN);
		assert(INVOKE(&a, 40, HK_WD_CHECKIN) == HK_WD_OK && wd.deadline == 160);
		assert(wd.checkins == 1 && hk_watchdog_fire(&wd, 160));
	} else if (!strcmp(argv[1], "report")) {
		uint8_t data[HK_WD_REPORT_BYTES];
		char part[2 * HK_WD_REPORT_PART + 2];
		for (unsigned i = 0; i < sizeof(data); i++) data[i] = (uint8_t)i;
		for (unsigned i = 0; i < sizeof(data); i += HK_WD_REPORT_PART) {
			memset(part, '!', sizeof(part));
			hk_watchdog_part(part, data + i);
			assert(strlen(part) == 2 * HK_WD_REPORT_PART && part[sizeof(part) - 1] == '!');
			for (unsigned j = 0; j < HK_WD_REPORT_PART; j++) {
				unsigned byte;
				assert(sscanf(part + 2 * j, "%2x", &byte) == 1 && byte == data[i + j]);
			}
		}
	} else if (!strcmp(argv[1], "selectors")) {
		assert(hk_watchdog_method(&wd, &a, 30, 0, 1, 0, &scalar, NULL) == HK_WD_OK && scalar == 1);
		assert(hk_watchdog_method(&wd, &a, 31, 5, 1, 0, &scalar, NULL) == HK_WD_OK && !scalar);
		assert(hk_watchdog_method(&wd, &a, 32, 9, 0, 2, NULL, status + 1) == HK_WD_OK);
		assert(status[0] && !status[1] && !status[2] && status[3] && wd.deadline == 130);
		for (int i = 2; i <= 10; i++) {
			if (i != 3 && i != 4 && i != 5 && i != 9) {
				assert(INVOKE(&a, 33, i) == HK_WD_UNSUPPORTED);
			}
		}
		assert(!wd.checkins && wd.deadline == 130);
	} else if (!strcmp(argv[1], "malformed")) {
		assert(hk_watchdog_method(&wd, &a, 12, 0, 1, 0, NULL, NULL) == HK_WD_BAD_ARGUMENT);
		assert(hk_watchdog_method(&wd, &a, 13, 1, 1, 0, &scalar, NULL) == HK_WD_BAD_ARGUMENT);
		assert(hk_watchdog_method(&wd, &a, 14, 9, 0, 1, NULL, status) == HK_WD_BAD_ARGUMENT);
		assert(hk_watchdog_method(&wd, &a, 15, 9, 0, 2, NULL, NULL) == HK_WD_BAD_ARGUMENT);
		assert(hk_watchdog_method(&wd, &a, 16, 3, 0, 1, NULL, status) == HK_WD_BAD_ARGUMENT);
		assert(status[0] && scalar == 4 && wd.deadline == 130 && !wd.paused && !wd.checkins);
	} else if (!strcmp(argv[1], "deadline")) {
		assert(!hk_watchdog_fire(&wd, 129));
		assert(INVOKE(&a, 130, HK_WD_CHECKIN) == HK_WD_TOO_LATE);
		assert(hk_watchdog_fire(&wd, 130) && !hk_watchdog_fire(&wd, 131));
		hk_watchdog_release(&wd, &a);
		assert(!hk_watchdog_claim(&wd, &b, 140));
	} else if (!strcmp(argv[1], "restart")) {
		hk_watchdog_release(&wd, &a);
		assert(!hk_watchdog_claim(&wd, NULL, 50));
		assert(hk_watchdog_claim(&wd, &b, 90) && wd.deadline == 130);
		assert(INVOKE(&a, 99, HK_WD_CHECKIN) == HK_WD_NOT_OPEN);
		assert(INVOKE(&b, 100, HK_WD_CHECKIN) == HK_WD_OK && wd.deadline == 220);
		hk_watchdog_release(&wd, &b);
		assert(!hk_watchdog_claim(&wd, &a, 220) && hk_watchdog_fire(&wd, 220));
	} else if (!strcmp(argv[1], "pause")) {
		assert(INVOKE(&a, 40, 3) == HK_WD_OK && wd.paused && wd.deadline == 160);
		assert(INVOKE(&a, 70, 3) == HK_WD_OK && wd.deadline == 160);
		assert(INVOKE(&a, 90, 4) == HK_WD_OK && !wd.paused && wd.deadline == 210);
		assert(INVOKE(&a, 95, 4) == HK_WD_OK && wd.deadline == 210);
		assert(INVOKE(&a, 99, 3) == HK_WD_OK && hk_watchdog_fire(&wd, 219));
	} else if (!strcmp(argv[1], "stale")) {
		for (uint64_t now = 129; now < 10000; now += 119) {
			assert(INVOKE(&a, now, 1) == HK_WD_OK && !hk_watchdog_fire(&wd, now + 1));
		}
		assert(wd.checkins > 80 && hk_watchdog_fire(&wd, wd.deadline));
	} else if (!strcmp(argv[1], "overflow")) {
		wd.deadline = UINT64_MAX - 1;
		assert(INVOKE(&a, UINT64_MAX - 2, 1) == HK_WD_OK && wd.deadline == UINT64_MAX);
		assert(hk_watchdog_fire(&wd, UINT64_MAX));
	} else {
		return 1;
	}
	printf("watchdog: %s passed\n", argv[1]);
	return 0;
}
