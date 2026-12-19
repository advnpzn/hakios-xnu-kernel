/*
 * Userspace watchdog policy. The service holds the lock. All deadlines use
 * mach_absolute_time(), which stops across sleep on the platform expert.
 */
#ifndef HAKIOS_WATCHDOG_H
#define HAKIOS_WATCHDOG_H

#include <stdint.h>
#include <stdbool.h>

struct hk_watchdog {
	const void *owner;               /* identity only, never dereferenced */
	uint64_t period;
	uint64_t deadline;               /* zero until watchdogd opens the device */
	uint64_t checkins;
	bool paused;
	bool expired;
	bool observe_services;          /* selector 5 only, independent of the timer */
};

/* The private panic record can contain binary data and line breaks. Keep
 * it out of the system log. Encode each bounded part for the RAM trace. */
#define HK_WD_REPORT_BYTES 2048u
#define HK_WD_REPORT_PART 64u
static inline void
hk_watchdog_part(char *out, const uint8_t *data)
{
	static const char hex[] = "0123456789abcdef";
	for (unsigned i = 0; i < HK_WD_REPORT_PART; i++) {
		out[2 * i] = hex[data[i] >> 4];
		out[2 * i + 1] = hex[data[i] & 15];
	}
	out[2 * HK_WD_REPORT_PART] = 0;
}

enum hk_watchdog_method {
	HK_WD_ENABLED = 0,
	HK_WD_CHECKIN = 1,
	HK_WD_PANIC = 2,
	HK_WD_PAUSE = 3,
	HK_WD_RESUME = 4,
	HK_WD_DEFANGED = 5,
	HK_WD_IOKIT = 9
};

enum hk_watchdog_result {
	HK_WD_OK,
	HK_WD_BAD_ARGUMENT,
	HK_WD_UNSUPPORTED,
	HK_WD_NOT_OPEN,
	HK_WD_TOO_LATE
};

static inline bool
hk_watchdog_escalate(struct hk_watchdog *wd, const void *owner, uint32_t input_bytes,
    uint32_t output_scalars, uint32_t output_bytes)
{
	/* 24B119 sends one fixed-sized diagnostic. It expects the machine
	 * to stop, even if the last check-in deadline has just passed. */
	if (!owner || owner != wd->owner || wd->expired || input_bytes != HK_WD_REPORT_BYTES ||
	    output_scalars || output_bytes) {
		return false;
	}
	wd->expired = true;
	return true;
}

static inline bool
hk_watchdog_timeout_valid(uint32_t seconds)
{
	return seconds >= 10 && seconds <= 600;
}

static inline bool
hk_watchdog_due(const struct hk_watchdog *wd, uint64_t now)
{
	return wd->deadline && now >= wd->deadline;
}

static inline uint64_t
hk_watchdog_next(const struct hk_watchdog *wd, uint64_t now)
{
	return now > UINT64_MAX - wd->period ? UINT64_MAX : now + wd->period;
}

static inline bool
hk_watchdog_claim(struct hk_watchdog *wd, const void *owner, uint64_t now)
{
	if (!owner || !wd->period || wd->owner || wd->expired || hk_watchdog_due(wd, now)) {
		return false;
	}
	wd->owner = owner;
	/* Restarting the daemon does not buy time until it actually checks in. */
	if (!wd->deadline) {
		wd->deadline = hk_watchdog_next(wd, now);
	}
	return true;
}

static inline void
hk_watchdog_release(struct hk_watchdog *wd, const void *owner)
{
	if (owner && wd->owner == owner) {
		wd->owner = 0;
		wd->paused = false;
		/* Do not cancel the timer when a monitored process dies. */
	}
}

static inline enum hk_watchdog_result
hk_watchdog_method(struct hk_watchdog *wd, const void *owner, uint64_t now,
    uint32_t selector, uint32_t scalars, uint32_t bytes, uint64_t *scalar, uint8_t *data)
{
	if (!owner || wd->owner != owner) {
		return HK_WD_NOT_OPEN;
	}
	if (wd->expired || hk_watchdog_due(wd, now)) {
		return HK_WD_TOO_LATE;
	}
	switch (selector) {
	case HK_WD_ENABLED:
	case HK_WD_DEFANGED:
		if (scalars != 1 || !scalar || bytes) {
			return HK_WD_BAD_ARGUMENT;
		}
		*scalar = selector == HK_WD_ENABLED ? !wd->paused : wd->observe_services;
		break;
	case HK_WD_IOKIT:
		if (scalars || bytes != 2 || !data) {
			return HK_WD_BAD_ARGUMENT;
		}
		/* No separate registry-busy or IOKit stall monitor. */
		data[0] = data[1] = 0;
		break;
	case HK_WD_CHECKIN:
	case HK_WD_PAUSE:
	case HK_WD_RESUME:
		if (scalars || bytes) {
			return HK_WD_BAD_ARGUMENT;
		}
		if (selector == HK_WD_CHECKIN) {
			wd->checkins++;
			wd->paused = false;
			wd->deadline = hk_watchdog_next(wd, now);
		} else if (selector == HK_WD_PAUSE && !wd->paused) {
			/* Bound the power transition to one period of AWAKE time.
			 * Repeated pauses cannot leave monitoring off forever. */
			wd->paused = true;
			wd->deadline = hk_watchdog_next(wd, now);
		} else if (selector == HK_WD_RESUME && wd->paused) {
			wd->paused = false;
			wd->deadline = hk_watchdog_next(wd, now);
		}
		break;
	default:
		return HK_WD_UNSUPPORTED;
	}
	return HK_WD_OK;
}

static inline bool
hk_watchdog_fire(struct hk_watchdog *wd, uint64_t now)
{
	if (wd->expired || !hk_watchdog_due(wd, now)) {
		return false;
	}
	wd->expired = true;
	return true;
}
#endif
