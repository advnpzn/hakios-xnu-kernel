/* Part of the loader (included by loader.c, not compiled alone): bootloader restart on a Qualcomm Gen2 PON. */
/* Optional Qualcomm Gen2 primary PON, version 5 SPMI arbiter.
 * The RAM loader runs single-threaded with no active kernel on reset.
 * Only the firmware's boot reason is writable, never reset sequencing.
 * Layout: qpnp_pon_set_restart_reason() in drivers/input/misc/qpnp-power-on.c.
 */
#ifndef HAKIOS_RAM_PON_H
#define HAKIOS_RAM_PON_H

struct ram_pon {
	uint32_t core, cnfg, observer, channels;
	uint32_t ee, channel, peripheral;
};

#ifdef LOADER_RAM_ONLY
#include "../../../../drivers/board/spmi_regs.h"

#define PON_RB_SPARE   0x8f
#define PON_BOOTLOADER 2

static int
ram_pon_wait(uint64_t address)
{
	for (unsigned i = 0; i < ARB_TRANSFER_TIMEOUT_US; i++) {
		uint32_t status = pon_rd(address + CHANNEL_STATUS);
		if (status & (STATUS_DENIED | STATUS_DROPPED | STATUS_FAILURE)) {
			return 0;
		}
		if (status & STATUS_DONE) {
			return 1;
		}
		pon_wait_us();
	}
	return 0;
}

static int
ram_pon_read(uint64_t observer, unsigned reg, uint8_t *v)
{
	pon_wr(observer + CHANNEL_COMMAND, COMMAND_READ | (reg << 4));
	if (!ram_pon_wait(observer)) {
		return 0;
	}
	*v = (uint8_t)pon_rd(observer + OBSERVER_DATA0);
	return 1;
}

/* The version, channel, owner, peripheral and type must still match the initial probe. */
static int
ram_pon_bootloader(const struct ram_pon *p)
{
	uint32_t n = p->channel, count;
	uint8_t type, sub, before, value, after;

	if (!p->core || !p->cnfg || !p->observer || !p->channels || !p->peripheral ||
	    p->ee > 7 || n >= ARB_MAX_CHANNELS || pon_rd(p->core + ARB_VERSION) != ARB_VERSION_5) {
		return 0;
	}
	count = pon_rd(p->core + ARB_FEATURES) & 0x7ff;
	if (count <= n || count > ARB_MAX_CHANNELS ||
	    SPMI_ID_OF(pon_rd(p->core + ARB_CHANNEL(n))) != p->peripheral ||
	    (pon_rd(p->cnfg + ARB_OWNER(n)) & 7) != p->ee) {
		return 0;
	}
	uint64_t observer = p->observer + ARB_OBSERVER_SIZE * p->ee + ARB_OBSERVER_CHANNEL * n;
	uint64_t writer = p->channels + ARB_WRITE_CHANNEL * n;

	if (!ram_pon_read(observer, 4, &type) || type != 1 ||
	    !ram_pon_read(observer, 5, &sub) || sub != 4 ||
	    !ram_pon_read(observer, PON_RB_SPARE, &before)) {
		return 0;
	}
	/* The non-legacy Gen2 layout uses bits 7:1. Leave bit 0 untouched. */
	value = (before & 1) | (PON_BOOTLOADER << 1);
	if (value == before) {
		return 1;
	}
	pon_wr(writer + CHANNEL_WDATA0, value);
	pon_wr(writer + CHANNEL_COMMAND, COMMAND_WRITE | (PON_RB_SPARE << 4));
	return ram_pon_wait(writer) && ram_pon_read(observer, PON_RB_SPARE, &after) && after == value;
}
#endif
#endif
