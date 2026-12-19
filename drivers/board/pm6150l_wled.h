/*
 * PM6150L WLED5, a firmware-initialized 12-bit LCD backlight.
 * Register layout: LineageOS/android_kernel_xiaomi_sm6250, qcom-spmi-wled.c.
 * Port notes: qdizax-w/hakios-sm7125, drivers/power/hakios.miatoll_backlight.c.
 *
 * Never program supply, boost, current, flash, routing, protection or enable
 * registers. Drive only the brightness of the single running modulator.
 */
#ifndef HAKIOS_PM6150L_WLED_H
#define HAKIOS_PM6150L_WLED_H

#include <sys/board/input.h>
#include "spmi.h"

#define WLED_SYNC    0x65
#define WLED_MIN     48
#define WLED_MAX     4095

struct wled_panel {
	vm_offset_t observer;
	vm_offset_t writer;
	uint8_t low, bit;
	uint32_t original;
	bool active;
};

static struct wled_panel wled;

/* The same 0..1000 scale as DCS. Only an explicit display-off request sets zero. */
static uint32_t
wled_level(uint32_t level)
{
	uint64_t p = level > 1000 ? 1000 : level;
	return WLED_MIN + (uint32_t)((WLED_MAX - WLED_MIN) * p * p / 1000000);
}

static bool
wled_get(vm_offset_t obs, uint8_t reg, uint8_t *value, uint32_t length)
{
	const char *err;

	hakios_spmi_lock();
	err = hakios_spmi_read(obs, reg, value, length);
	hakios_spmi_unlock();
	return err == NULL;
}

static bool
wled_start(const struct hakios_wled5 *cfg, bool write)
{
	struct hakios_spmi arb;
	vm_offset_t ctrl = 0;
	uint32_t channel = 0;
	uint8_t c[2], s[2], a[5], b[5], strings, sync;
	bool owned = false;

	wled = (struct wled_panel){ 0 };
	if (!cfg || !cfg->control || !cfg->sink || cfg->control == cfg->sink ||
	    !cfg->strings || (cfg->strings & 0xf) || !hakios_spmi_map(&arb) ||
	    arb.version < ARB_VERSION_5 || arb.version >= ARB_VERSION_7 || cfg->channel >= arb.channels) {
		return false;
	}
	for (uint32_t i = 0; i < arb.channels; i++) {
		uint32_t id = SPMI_ID_OF(hakios_spmi_channel_map(&arb, i));

		if (id == cfg->control) {
			ctrl = hakios_spmi_observer(&arb, i);
		} else if (id == cfg->sink && i == cfg->channel) {
			channel = i;
			owned = hakios_spmi_channel_owner(&arb, i) == arb.system;
			wled.observer = hakios_spmi_observer(&arb, i);
		}
	}
	if (!ctrl || !wled.observer || !wled_get(ctrl, 0x04, c, 2) || !wled_get(wled.observer, 0x04, s, 2) ||
	    !wled_get(wled.observer, 0x46, &strings, 1) || !wled_get(wled.observer, 0x50, a, 5) ||
	    !wled_get(wled.observer, 0x60, b, 5) || !wled_get(wled.observer, WLED_SYNC, &sync, 1)) {
		say("wled: cannot read the PM6150L\n");
		return false;
	}
	say("wled: control %x/%x sink %x/%x strings %x sync %x, channel %u owned %u\n",
	    c[0], c[1], s[0], s[1], strings, sync, channel, (unsigned)owned);
	say("wled: A en %x src %x width %x raw %u, B en %x src %x width %x raw %u\n",
	    a[0], a[1], a[2], a[3] + 256u * a[4], b[0], b[1], b[2], b[3] + 256u * b[4]);
	/* Only accept the routing supplied by the board and a single active
	 * 12-bit modulator. Firmware may leave both sync bits set. */
	if (!write || !owned || c[0] != 0x17 || c[1] != 0x12 ||
	    s[0] != 0x17 || s[1] != 0x13 || strings != cfg->strings || (sync != 3 && sync != 0) ||
	    a[0] != 0x80 || a[1] || a[2] || a[4] > 15 || b[0] || b[1] || b[2]) {
		return false;
	}
	wled.original = a[3] | ((uint32_t)a[4] << 8);
	if (wled.original == 0) {
		return false;
	}
	wled.low = 0x53;
	wled.bit = 1;
	wled.writer = hakios_spmi_map_write(&arb, channel);
	wled.active = wled.writer != 0;
	return wled.active;
}

static bool
wled_set(uint32_t raw, bool quiesce)
{
	uint8_t cur[2], sync, end;
	bool ok;

	if (!wled.active || !wled.writer || raw > WLED_MAX || wled.low != 0x53 || wled.bit != 1) {
		return false;
	}
	/* At quiesce all other cores are parked and interrupts are masked. A lock held
	 * by a parked core cannot be acquired. Normal changes take the shared bus. */
	if (!quiesce) {
		hakios_spmi_lock();
	}
	ok = hakios_spmi_read(wled.observer, WLED_SYNC, &sync, 1) == NULL && (sync == 0 || sync == 3) &&
	    hakios_spmi_write(wled.writer, wled.low, (uint8_t)raw) == NULL &&
	    hakios_spmi_write(wled.writer, wled.low + 1, (uint8_t)(raw >> 8)) == NULL &&
	    hakios_spmi_read(wled.observer, wled.low, cur, 2) == NULL &&
	    (cur[0] | ((uint32_t)cur[1] << 8)) == raw;
	if (ok) {
		/* Make a rising edge on A even if the splash left both sync bits set. */
		bool raised = hakios_spmi_write(wled.writer, WLED_SYNC, 0) == NULL &&
		    hakios_spmi_write(wled.writer, WLED_SYNC, wled.bit) == NULL;
		bool cleared = hakios_spmi_write(wled.writer, WLED_SYNC, 0) == NULL;

		ok = raised && cleared && hakios_spmi_read(wled.observer, WLED_SYNC, &end, 1) == NULL && end == 0 &&
		    hakios_spmi_read(wled.observer, wled.low, cur, 2) == NULL &&
		    (cur[0] | ((uint32_t)cur[1] << 8)) == raw;
	}
	if (!quiesce) {
		hakios_spmi_unlock();
	}
	if (!ok) {
		wled.active = false;
		say("wled: transfer or readback failed. Further updates disabled\n");
	}
	return ok;
}

#endif
