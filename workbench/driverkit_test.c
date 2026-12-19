/* HakiOS daemon IPC is opt-in and never accepts a collection to load. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../kernel/overlay/libkern/c++/hakios_driverkit.h"

int
main(int argc, char **argv)
{
	if (argc == 1) {
		puts("off other queue readiness registration extensions malformed");
		return 0;
	}
	assert(argc == 2);
	if (!strcmp(argv[1], "off")) {
		for (unsigned r = HK_DK_OTHER; r <= HK_DK_FILESET; r++) {
			assert(hk_driverkit_action(0, r, true, true, 1, true, 0) == HK_DK_REJECT);
			assert(hk_driverkit_action(2, r, false, false, 0, false, 0) == HK_DK_REJECT);
		}
	} else if (!strcmp(argv[1], "other")) {
		assert(hk_driverkit_action(1, HK_DK_OTHER, true, true, 1, true, 0) == HK_DK_REJECT);
		assert(hk_driverkit_action(1, 42, false, false, 0, false, 0) == HK_DK_REJECT);
	} else if (!strcmp(argv[1], "queue") || !strcmp(argv[1], "readiness")) {
		enum hk_dk_request r = argv[1][0] == 'q' ? HK_DK_QUEUE : HK_DK_READY;
		assert(hk_driverkit_action(1, r, false, false, 0, false, 0) == HK_DK_DISPATCH);
		assert(hk_driverkit_action(1, r, true, true, 0, false, 0) == HK_DK_DISPATCH);
		assert(hk_driverkit_action(1, r, true, false, 0, false, 0) == HK_DK_MALFORMED);
		assert(hk_driverkit_action(1, r, true, true, 1, true, 0) == HK_DK_MALFORMED);
	} else if (!strcmp(argv[1], "registration")) {
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 1, true, 0) == HK_DK_REGISTER);
	} else if (!strcmp(argv[1], "extensions")) {
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 1, true, 1) == HK_DK_REJECT);
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 2, true, 0) == HK_DK_REJECT);
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 2, false, 0) == HK_DK_REJECT);
	} else if (!strcmp(argv[1], "malformed")) {
		assert(hk_driverkit_action(1, HK_DK_FILESET, false, false, 0, false, 0) == HK_DK_MALFORMED);
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, false, 0, false, 0) == HK_DK_MALFORMED);
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 0, false, 0) == HK_DK_MALFORMED);
		assert(hk_driverkit_action(1, HK_DK_FILESET, true, true, 1, false, 0) == HK_DK_MALFORMED);
	} else {
		return 1;
	}
	printf("driverkit: %s passed\n", argv[1]);
	return 0;
}
