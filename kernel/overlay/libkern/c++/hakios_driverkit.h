/*
 * IPC for a built-in-only kernel. Called AFTER the normal host-privilege,
 * management-entitlement and BootKC-only checks in OSKext::handleRequest.
 * A registration contains exactly one argument, an empty personalities
 * array. Never acknowledge files, extensions or unsupported operations.
 */
#ifndef HAKIOS_DRIVERKIT_H
#define HAKIOS_DRIVERKIT_H
#include <stdbool.h>
#include <stdint.h>

enum hk_dk_request {
	HK_DK_OTHER,
	HK_DK_QUEUE,
	HK_DK_READY,
	HK_DK_FILESET
};

enum hk_dk_action {
	HK_DK_REJECT,
	HK_DK_MALFORMED,
	HK_DK_DISPATCH,
	HK_DK_REGISTER
};

static inline enum hk_dk_action
hk_driverkit_action(uint32_t mode, enum hk_dk_request request, bool has_args,
    bool is_dict, unsigned count, bool is_array, unsigned personalities)
{
	if (mode != 1 || request == HK_DK_OTHER) {
		return HK_DK_REJECT;
	}
	if (has_args && !is_dict) {
		return HK_DK_MALFORMED;
	}
	switch (request) {
	case HK_DK_QUEUE:
	case HK_DK_READY:
		return count ? HK_DK_MALFORMED : HK_DK_DISPATCH;
	case HK_DK_FILESET:
		if (!has_args || !count || (count == 1 && !is_array)) {
			return HK_DK_MALFORMED;
		}
		return count == 1 && is_array && !personalities ? HK_DK_REGISTER : HK_DK_REJECT;
	default:
		return HK_DK_REJECT;
	}
}
#endif
