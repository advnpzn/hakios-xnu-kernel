/* Qualcomm TLMM with GPIOs split across tiles. Keep the pin's original
 * number within its tile, as in pinctrl-msm.c and pinctrl-atoll.c. */
#ifndef HAKIOS_TILED_TLMM_H
#define HAKIOS_TILED_TLMM_H

#include "board.h"

static inline vm_offset_t
hakios_tiled_gpio(const struct hakios_tiled_pins *pins, unsigned gpio)
{
	if (!pins || gpio >= HAKIOS_TLMM_GPIOS) {
		return 0;
	}
	unsigned tile = pins->gpio_tiles[gpio];
	if (!tile || tile > HAKIOS_TLMM_TILES) {
		return 0;
	}
	uint32_t base = pins->bases[tile - 1];
	if (!base || (base & 0xfffff)) {
		return 0;
	}
	return (vm_offset_t)base + 0x1000UL * gpio;
}

#endif
