/*
 * PM6150 QG and ADC5. Reference register layout and scales in the SM6250
 * qg-reg.h, qg-util.c, qcom-spmi-adc5.c and qcom-vadc-common.c.
 * All bus addresses come from the package. Never hold the gauge or program
 * the charger. Board samples use only the selected ADC5 and its
 * thermistor GPIO, with the handoff state checked and restored.
 */
#ifndef HAKIOS_PM6150_QG_H
#define HAKIOS_PM6150_QG_H

#include "spmi.h"

#define QG_NO_TEMP (-2730)

struct qg_bus {
	vm_offset_t gauge, usb, charger, adc, writer;
	vm_offset_t nvm_pin, nvm_writer;
	bool adc_fault, board_adc, secondary;
};

struct qg_reading {
	int mv, ma, tenths;
	unsigned usb, state, flags;
	unsigned attempts;
	const char *field, *problem;
};

static const char *
qg_read(vm_offset_t channel, uint8_t offset, uint8_t *bytes, unsigned count)
{
	const char *err;

	hakios_spmi_lock();
	err = hakios_spmi_read(channel, offset, bytes, count);
	hakios_spmi_unlock();
	return err;
}

static bool
qg_get(vm_offset_t channel, uint8_t offset, uint8_t *bytes, unsigned count)
{
	return !qg_read(channel, offset, bytes, count);
}

static bool
qg_open(struct qg_bus *bus, const struct hakios_qg *cfg, bool therm)
{
	struct hakios_spmi arb;
	bool ours;
	int n;

	*bus = (struct qg_bus){0};
	if (!cfg || !cfg->gauge || !cfg->charger || !cfg->usb || !hakios_spmi_map(&arb) ||
	    arb.version < ARB_VERSION_5 || arb.version >= ARB_VERSION_7) {
		return false;
	}
	int g = hakios_spmi_find(&arb, cfg->gauge, NULL);
	int u = hakios_spmi_find(&arb, cfg->usb, NULL);
	int c = hakios_spmi_find(&arb, cfg->charger, NULL);
	if (g < 0 || u < 0 || c < 0 || g == u || g == c || u == c) {
		return false;
	}
	bus->gauge = hakios_spmi_observer(&arb, g);
	bus->usb = hakios_spmi_observer(&arb, u);
	bus->charger = hakios_spmi_observer(&arb, c);
	if (!therm) {
		return true;
	}
	n = hakios_spmi_find(&arb, cfg->adc, &ours);
	if (n < 0 || n != cfg->adc_channel || !ours || n == g || n == c || n == u || cfg->thermistor != 0x4a) {
		return false;
	}
	bus->adc = hakios_spmi_observer(&arb, n);
	bus->writer = hakios_spmi_map_write(&arb, n);
	return bus->writer != 0;
}

/* 100 kOhm NTC, 1.875 V reference, 0x70e4 full scale. The calibrated part of
 * the table spans 0..60 C. Neither a short nor an open circuit is a reading. */
static int
qg_ntc(uint16_t code)
{
	static const uint16_t mv[] = {
		1475, 1438, 1400, 1360, 1318, 1276, 1232, 1187, 1142, 1097, 1051, 1005, 960,
		915, 871, 828, 786, 745, 705, 666, 629, 594, 560, 527, 497, 467, 439, 413, 388, 365, 343
	};
	uint32_t v = code * 1875u / 0x70e4u;

	for (unsigned j = 1; j < sizeof(mv) / sizeof(mv[0]); j++) {
		if (mv[j - 1] >= v && v >= mv[j]) {
			return (int)((j - 1) * 20 + 20 * (mv[j - 1] - v) / (mv[j - 1] - mv[j]));
		}
	}
	return QG_NO_TEMP;
}

/* Board NTCs use the ADC5 100 kOhm 1.875 V curve, distinct from the
 * battery. Reference: Xiaomi gram-q-oss, qcom-vadc-common.c. The table
 * covers 0..85 C at 5 C intervals. Discard out-of-range conversions. */
static int
qg_board_ntc(uint16_t code)
{
	static const uint16_t mv[] = {
		1463, 1370, 1268, 1160, 1049, 937, 828, 726, 630,
		544, 467, 399, 340, 290, 247, 209, 179, 153
	};
	uint32_t uv = (uint32_t)((uint64_t)code * 1875000u / 0x70e4u);
	for (unsigned i = 1; i < sizeof(mv) / sizeof(mv[0]); ++i) {
		uint32_t upper = mv[i - 1] * 1000u, lower = mv[i] * 1000u;
		if (lower <= uv && uv <= upper) {
			return (int)((i - 1) * 50 + ((upper - uv) * 50 + (upper - lower) / 2) / (upper - lower));
		}
	}
	return QG_NO_TEMP;
}

/* Locate the separate PM6150L ADC by PPID and identify the handoff
 * before considering any conversion. No charger register is writable. */
static void
qg_board_open(struct qg_bus *bus, struct qg_bus *aux, const struct hakios_pmic_cooling *cfg)
{
	struct hakios_spmi arb;
	bool ours = false;
	uint8_t type[2], control[6], status;
	*aux = (struct qg_bus){0};
	bus->board_adc = false;
	bus->nvm_pin = bus->nvm_writer = 0;
	if (!bus->writer || cfg->thermistors[0] != 0x52 || cfg->thermistors[1] != 0x431 ||
	    cfg->thermistors[2] != 0x4d || cfg->thermistors[3] != 0x4f ||
	    !hakios_spmi_map(&arb) || arb.version < ARB_VERSION_5 || arb.version >= ARB_VERSION_7) return;
	if (cfg->nvm_gpio == 0xc0) {
		int idx = hakios_spmi_find(&arb, cfg->nvm_gpio, &ours);
		if (idx >= 0) {
			vm_offset_t gpio = hakios_spmi_observer(&arb, idx);
			uint8_t pins[7];
			if (qg_get(gpio, 4, type, 2) && qg_get(gpio, 0x40, pins, 7))
				printf("qg: NVM GPIO channel %d owned %u type %x/%x control %x %x %x %x %x %x %x\n",
				    idx, ours, type[0], type[1], pins[0], pins[1], pins[2], pins[3], pins[4], pins[5], pins[6]);
			if (ours && idx == cfg->nvm_gpio_channel && gpio != bus->adc &&
			    qg_get(gpio, 4, type, 2) && type[0] == 0x10 && type[1] == 0x11) {
				bus->nvm_pin = gpio;
				bus->nvm_writer = hakios_spmi_map_write(&arb, idx);
				bus->board_adc = bus->nvm_writer != 0;
			}
		}
	}
	int n = hakios_spmi_find(&arb, cfg->thermistors[1], &ours);
	if (n < 0) {
		printf("qg: no secondary ADC5 route\n");
		return;
	}
	vm_offset_t channel = hakios_spmi_observer(&arb, n);
	if (!qg_get(channel, 4, type, 2) || !qg_get(channel, 0x42, control, 6) ||
	    !qg_get(channel, 8, &status, 1)) return;
	printf("qg: ADC5 secondary channel %d owned %u type %x/%x status %x control %x %x %x %x %x %x\n",
	    n, ours, type[0], type[1], status, control[0], control[1], control[2], control[3], control[4], control[5]);
	if (!ours || n != cfg->aux_adc_channel || channel == bus->adc || type[0] != 8 || type[1] != 0x30) return;
	aux->adc = channel;
	aux->secondary = true;
	aux->writer = hakios_spmi_map_write(&arb, n);
}

static bool
qg_set(struct qg_bus *bus, uint8_t reg, uint8_t value)
{
	uint8_t check;
	const char *err;

	bool input = bus->secondary ? (value == 0x4d || value == 0x4f || value == 0x55) :
	    (value == 0x4a || value == 0x4b || (bus->board_adc && value == 0x52));
	if (!bus->writer || !((reg == 0x44 && input) ||
	    (reg == 0x45 && (value == (bus->secondary ? 0 : 1) || value == 2)) ||
	    (reg == 0x46 && (value == 0 || value == 0x80)) ||
	    (reg == 0x47 && value == 0x80))) {
		return false;
	}
	hakios_spmi_lock();
	err = hakios_spmi_write(bus->writer, reg, value);
	hakios_spmi_unlock();
	return !err && (reg == 0x47 || (qg_get(bus->adc, reg, &check, 1) && check == value));
}

/* Only use an idle ADC5 user peripheral in the recorded handoff state for
 * that PMIC. Restore all changed controls even on failure.
 * A failed transfer or timeout during a conversion disables further writes. */
static int
qg_temperature(struct qg_bus *bus, uint8_t input)
{
	static const uint8_t idle[] = { 0x18, 0x80, 0x4b, 1, 0, 0 };
	static const uint8_t aux_idle[] = { 0x18, 0x80, 0x55, 0, 0, 0 };
	uint8_t type[2], control[6], status, data[2] = {0};
	bool ok = false, restored;

	if (bus->secondary ? (input != 0x4d && input != 0x4f) :
	    (input != 0x4a && (!bus->board_adc || input != 0x52))) return QG_NO_TEMP;
	if (!bus->writer || bus->adc_fault || !qg_get(bus->adc, 4, type, 2) ||
	    type[0] != 8 || type[1] != (bus->secondary ? 0x30 : 0x28) ||
	    !qg_get(bus->adc, 0x42, control, 6) || memcmp(control, bus->secondary ? aux_idle : idle, 6) ||
	    !qg_get(bus->adc, 8, &status, 1) || (status & 2)) {
		return QG_NO_TEMP;
	}
	if (qg_set(bus, 0x44, input) && qg_set(bus, 0x45, 2) && qg_set(bus, 0x46, 0x80) &&
	    qg_set(bus, 0x47, 0x80)) {
		for (unsigned j = 0; j < 80; j++) {
			delay(200);
			if (!qg_get(bus->adc, 8, &status, 1)) {
				break;
			}
			if ((status & 3) == 1) {
				ok = qg_get(bus->adc, 0x50, data, 2);
				break;
			}
		}
	}
	restored = qg_set(bus, 0x46, 0);
	restored = qg_set(bus, 0x45, control[3]) && restored;
	restored = qg_set(bus, 0x44, control[2]) && restored;
	bus->adc_fault = !ok || !restored;
	if (bus->adc_fault) return QG_NO_TEMP;
	uint16_t code = (uint16_t)(data[0] | (data[1] << 8));
	return input == 0x4a ? qg_ntc(code) : qg_board_ntc(code);
}

/* GPIO1 is also the NVM thermistor's analog input. In the board's
 * pinctrl state bias-high-impedance clears MASTER_EN, bit 7 of EN_CTL.
 * Touch only that register and only for this measurement. */
static bool
qg_pin_enable(struct qg_bus *bus, bool on)
{
	uint8_t check, value = on ? 0x80 : 0;
	hakios_spmi_lock();
	const char *err = hakios_spmi_write(bus->nvm_writer, 0x46, value);
	hakios_spmi_unlock();
	return !err && qg_get(bus->nvm_pin, 0x46, &check, 1) && check == value;
}

static int
qg_nvm_temperature(struct qg_bus *bus, uint8_t input)
{
	static const uint8_t handoff[] = { 0, 0, 4, 0, 0, 1, 0x80 };
	uint8_t pins[7];
	if (!bus->board_adc || !bus->nvm_writer || bus->adc_fault || input != 0x52 ||
	    !qg_get(bus->nvm_pin, 0x40, pins, sizeof(pins)) ||
	    memcmp(pins, handoff, 6) || (pins[6] && pins[6] != 0x80)) return QG_NO_TEMP;
	if (!pins[6]) return qg_temperature(bus, input);
	int result = QG_NO_TEMP;
	if (qg_pin_enable(bus, false)) {
		delay(200);
		result = qg_temperature(bus, input);
	}
	if (!qg_pin_enable(bus, true)) {
		bus->adc_fault = true;
		return QG_NO_TEMP;
	}
	return result;
}

/* Re-read the complete read-only sample if the arbiter dropped a transfer
 * or the gauge updated between reads. Never repeat an ADC conversion here. */
#define QG_MAX_ATTEMPTS 3

static const char *
qg_pair(struct qg_bus *bus, struct qg_reading *out, bool *changed)
{
	uint8_t type[2], present, usb, state, flags, bytes[4], check[4];
	const char *err;

	out->field = "route";
	if (!bus->gauge || !bus->usb || !bus->charger) return "missing channel";
	out->field = "gauge type";
	if ((err = qg_read(bus->gauge, 4, type, 2))) return err;
	if (type[0] != 0x0d || (type[1] != 3 && type[1] != 4)) return "unsupported peripheral";
	out->field = "battery presence";
	if ((err = qg_read(bus->gauge, 8, &present, 1))) return err;
	if (!(present & 1)) return "absent";
	out->field = "USB";
	if ((err = qg_read(bus->usb, 0x10, &usb, 1))) return err;
	out->field = "charger state";
	if ((err = qg_read(bus->charger, 6, &state, 1))) return err;
	out->field = "charger flags";
	if ((err = qg_read(bus->charger, 0x0d, &flags, 1))) return err;
	out->field = "voltage/current";
	if ((err = qg_read(bus->gauge, 0xc0, bytes, 4))) return err;
	if ((err = qg_read(bus->gauge, 0xc0, check, 4))) return err;
	if (memcmp(bytes, check, 4)) {
		*changed = true;
		return "changed between reads";
	}
	uint16_t v = bytes[0] | (bytes[1] << 8);
	uint16_t i = bytes[2] | (bytes[3] << 8);
	int mv = (int)((uint64_t)v * 194637u / 1000000u);
	if (v == 0x8000) return "invalid voltage code";
	if (i == 0x8000) return "invalid current code";
	if (mv < 2700 || mv > 4600) return "voltage out of range";
	out->mv = mv;
	out->ma = (int)((int64_t)(int16_t)i * (type[1] == 3 ? 152588 : 305176) / 1000000);
	out->usb = !!(usb & 0x10);
	out->state = state & 7;
	out->flags = flags;
	return NULL;
}

static bool
qg_sample(struct qg_bus *bus, struct qg_reading *out)
{
	*out = (struct qg_reading){ .mv = -1, .tenths = QG_NO_TEMP };
	for (;;) {
		bool changed = false;
		out->attempts++;
		out->problem = qg_pair(bus, out, &changed);
		if (!out->problem) {
			out->tenths = qg_temperature(bus, 0x4a);
			return true;
		}
		if (out->attempts == QG_MAX_ATTEMPTS ||
		    (!changed && strcmp(out->problem, SPMI_SAYS_DROPPED))) return false;
	}
}
#endif
