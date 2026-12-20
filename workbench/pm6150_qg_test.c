/* Drive the actual PM6150 backend against the SPMI model, including failed conversions. */
#include <unistd.h>
#include "fakekernel.h"
#define SPMI_CHANNELS 512
#include "spmi_model.h"

static int held, bad;
uint32_t hakios_test_rd(vm_offset_t a) { return spmi_model_rd(a); }
void hakios_test_wr(vm_offset_t a, uint32_t v) { spmi_model_wr(a, v); }
vm_offset_t ml_io_map(vm_offset_t a, vm_size_t n __unused) { return a; }
void hakios_spmi_lock(void) { if (held++) bad++; }
void hakios_spmi_unlock(void) { if (--held) bad++; }
void hakios_tl(const char *format __unused, ...) {}
static uint64_t advance;
static uint64_t driver_clock(void) { return mach_absolute_time() + advance; }
#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#define CONFIG_BATTERY_PM6150 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#define mach_absolute_time driver_clock
#include "board/battery.c"
#undef mach_absolute_time
#undef printf

static struct hakios_battery_state report;
static unsigned reports, other_reports;
void
HakiosBatteryQGReport(const void *state, unsigned size)
{
	if (held || size != sizeof(report)) {
		bad++;
		return;
	}
	memcpy(&report, state, size);
	reports++;
}
void HakiosBatteryReport(const void *state __unused, unsigned size __unused) { other_reports++; }

static struct spmi_peripheral gauge = { .id = 0x48 }, charger = { .id = 0x10 },
    usb = { .id = 0x13 }, adc = { .id = 0x31 };
static bool stuck, lost, unstable, changing;
static bool nvm_timeout, pin_mismatch, pin_drop;
static unsigned setup_drops, triggers;
static unsigned poll_drops;
static bool conversion_fault;
static bool setup_mismatch, enable_drop, restore_drop;
static unsigned pairs;
static void
write_pin(struct spmi_peripheral *p, uint8_t reg, uint8_t v)
{
	if (!held || reg != 0x46 || (v && v != 0x80)) bad++;
	if (v && pin_mismatch) return;
	if (v && pin_drop) spmi.drop_reads = 1;
	p->reg[reg] = v;
}

static void
write_adc(struct spmi_peripheral *p, uint8_t reg, uint8_t v)
{
	if (!held || reg < 0x44 || reg > 0x47) bad++;
	if (reg == 0x45 && v == 2 && p->reg[0x44] == 0x52) {
		spmi.drop_reads = setup_drops;
		if (setup_mismatch) return;
	}
	if (enable_drop && reg == 0x46 && v == 0x80) spmi.drop_reads = 1;
	if (restore_drop && reg == 0x45 && v == 1) spmi.drop_reads = 1;
	if (lost && reg == 0x45 && v == 1) return;
	if (reg == 0x47) {
		triggers++;
		if ((p->id == 0x431 ? (p->reg[0x44] != 0x4d && p->reg[0x44] != 0x4f) :
		    (p->reg[0x44] != 0x4a && p->reg[0x44] != 0x52)) ||
		    p->reg[0x45] != 2 || p->reg[0x46] != 0x80 || v != 0x80) bad++;
		p->reg[8] = stuck || (nvm_timeout && p->reg[0x44] == 0x52) ? 2 : 1;
		if (conversion_fault) p->reg[8] |= 0x80;
		spmi.drop_reads = poll_drops;
		return;
	}
	p->reg[reg] = v;
}

static void
reading(struct spmi_peripheral *p, uint8_t reg)
{
	if (!held) bad++;
	if (reg == 0xc0) {
		pairs++;
		if (changing || (unstable && pairs == 2)) p->reg[reg]++;
	}
}

#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL %s line %d %s\n", argv[1], __LINE__, #c); return 1; } } while (0)
#define TEST(s) !strcmp(argv[1], s)
int
main(int argc, char **argv)
{
	if (argc != 2) {
		puts("read therm nvm owner wrong_channel missing wrong_mux busy idle subtype sensor unplugged"
		    " invalid_v invalid_i small unstable changing dropped lost_reads silent timeout restore invalid_temp"
		    " negative no_writer snapshot publish nvm-timeout pin-mismatch pin-drop dual-fault adc-drop adc-lost"
		    " setup-drop setup-lost setup-mismatch enable-drop restore-drop setup-write-drop"
		    " poll-drop poll-lost poll-timeout poll-fault");
		return 0;
	}
	board = "phone-video";
	const struct hakios_board *b = hakios_board();
	struct hakios_qg cfg = { .gauge = 0x48, .usb = 0x13, .charger = 0x10,
	    .adc = 0x31, .adc_channel = 168, .thermistor = 0x4a };
	struct qg_bus bus;
	struct qg_reading sample;
	spmi.core = b->spmi.core;
	spmi.cnfg = b->spmi.cnfg;
	spmi.channels = b->spmi.channels;
	spmi.observer = b->spmi.observer;
	spmi_channel(66, &gauge, 1);
	spmi_channel(67, &charger, 1);
	spmi_channel(68, &usb, 1);
	spmi_channel(168, &adc, TEST("owner"));
	gauge.reg[4] = 0xd;
	gauge.reg[5] = TEST("subtype") ? 1 : TEST("negative") ? 3 : 4;
	gauge.reg[8] = !TEST("unplugged");
	gauge.reg[0xc1] = TEST("small") ? 10 : TEST("invalid_v") ? 0x80 : 0x50;
	gauge.reg[0xc3] = TEST("invalid_i") ? 0x80 : TEST("negative") ? 0xf0 : 0x10;
	usb.reg[0x10] = 0x10;
	charger.reg[6] = 7;
	adc.reg[4] = 8;
	adc.reg[5] = TEST("sensor") ? 0 : 0x28;
	adc.reg[8] = TEST("busy") ? 2 : 0;
	adc.reg[0x42] = 0x18;
	adc.reg[0x43] = 0x80;
	adc.reg[0x44] = TEST("idle") ? 0x20 : 0x4b;
	adc.reg[0x45] = 1;
	adc.reg[0x51] = TEST("invalid_temp") ? 0xff : 0x2d;
	adc.written = write_adc;
	gauge.looked_at = reading;
	unstable = TEST("unstable");
	changing = TEST("changing");
	stuck = TEST("timeout");
	lost = TEST("restore");
	if (TEST("missing")) cfg.gauge++;
	if (TEST("wrong_channel")) cfg.adc_channel++;
	if (TEST("wrong_mux")) cfg.thermistor++;
	bool opened = qg_open(&bus, &cfg, !TEST("read") && !TEST("negative") && !TEST("no_writer"));
	EXPECT(!spmi.writes);
	if (TEST("poll-drop") || TEST("poll-lost") || TEST("poll-timeout") || TEST("poll-fault")) {
		bool success = TEST("poll-drop");
		poll_drops = TEST("poll-lost") ? 3 : 2;
		conversion_fault = TEST("poll-fault");
		stuck = TEST("poll-timeout");
		unsigned before = spmi.transfers;
		int value = qg_temperature(&bus, 0x4a);
		EXPECT(value == (success ? qg_ntc(0x2d00) : QG_NO_TEMP));
		EXPECT(bus.poll_retries == 2 && !spmi.drop_reads && !bus.preflight_retries);
		EXPECT(triggers == 1 && adc.writes == 7 && bus.adc_fault == !success);
		/* 3 preflight reads, 7 writes and 6 checks, status polls,
		 * one result read only after verified completion. */
		EXPECT(spmi.transfers - before == 16u + (stuck ? 80u : 3u) + (unsigned)success);
		EXPECT(adc.reg[0x44] == 0x4b && adc.reg[0x45] == 1 && !adc.reg[0x46]);
		EXPECT(bus.issue_count == (success ? 0u : 1u));
		if (!success) {
			EXPECT(!strcmp(bus.issues[0].stage, "adc-poll"));
			EXPECT(!strcmp(bus.issues[0].reason, stuck ? "timeout" :
			    conversion_fault ? "conversion fault" : SPMI_SAYS_DROPPED));
		}
		EXPECT(!held && !bad && !spmi.denied && !spmi.elsewhere);
		return 0;
	}
	if (TEST("adc-drop") || TEST("adc-lost")) {
		bool fail = TEST("adc-lost");
		EXPECT(opened && bus.writer);
		spmi.drop_reads = fail ? QG_MAX_ATTEMPTS + 1 : QG_MAX_ATTEMPTS - 1;
		unsigned before = spmi.transfers;
		int value = qg_temperature(&bus, 0x4a);
		EXPECT(bus.preflight_retries == QG_MAX_ATTEMPTS - 1 && !bus.adc_fault);
		EXPECT(value == (fail ? QG_NO_TEMP : qg_ntc(0x2d00)));
		EXPECT(spmi.writes == (fail ? 0u : 7u) && spmi.drop_reads == (fail ? 1u : 0u));
		EXPECT(bus.issue_count == (fail ? 1u : 0u));
		if (fail) EXPECT(spmi.transfers - before == QG_MAX_ATTEMPTS &&
		    !strcmp(bus.issues[0].stage, "adc-type") && !strcmp(bus.issues[0].reason, SPMI_SAYS_DROPPED));
		EXPECT(!held && !bad && !spmi.denied && !spmi.elsewhere);
		return 0;
	}
	bool inject = TEST("nvm-timeout") || TEST("pin-mismatch") || TEST("pin-drop") || TEST("dual-fault");
	bool verify = TEST("setup-drop") || TEST("setup-lost") || TEST("setup-mismatch") ||
	    TEST("enable-drop") || TEST("restore-drop");
	if (TEST("setup-write-drop")) {
		spmi.drop_writes = 1;
		EXPECT(opened && !qg_set(&bus, 0x45, 2, false));
		EXPECT(!bus.preflight_retries && !triggers && !adc.writes && bus.issue_count == 1);
		EXPECT(!strcmp(bus.issues[0].operation, "write") && !strcmp(bus.issues[0].reason, SPMI_SAYS_DROPPED));
		return 0;
	}
	if (TEST("nvm") || TEST("snapshot") || inject || verify) {
		struct hakios_pmic_cooling cfg2 = { .thermistors = { 0x52, 0x431, 0x4d, 0x4f },
		    .aux_adc_channel = 188, .nvm_gpio = 0xc0, .nvm_gpio_channel = 179, .cell_band = {151,450} };
		struct qg_bus aux;
		static struct spmi_peripheral pin = { .id = 0xc0 };
		pin.reg[4] = 0x10;
		pin.reg[5] = 0x11;
		pin.reg[0x42] = 4;
		pin.reg[0x45] = 1;
		pin.reg[0x46] = 0x80;
		pin.written = write_pin;
		spmi_channel(179, &pin, 1);
		static struct spmi_peripheral aux_adc = { .id = 0x431 };
		spmi_channel(188, &aux_adc, 1);
		memcpy(aux_adc.reg, adc.reg, sizeof(adc.reg));
		aux_adc.reg[5] = 0x30;
		aux_adc.reg[0x44] = 0x55;
		aux_adc.reg[0x45] = 0;
		aux_adc.written = write_adc;
		EXPECT(opened && qg_temperature(&bus, 0x52) == QG_NO_TEMP && !spmi.writes);
		qg_board_open(&bus, &aux, &cfg2);
		EXPECT(!aux.writer && !bus.nvm_writer && qg_nvm_temperature(&bus, 0x52) == QG_NO_TEMP);
		spmi_channel(179, &pin, 0);
		spmi_channel(188, &aux_adc, 0);
		cfg2.aux_adc_channel++;
		qg_board_open(&bus, &aux, &cfg2);
		EXPECT(!aux.writer);
		cfg2.aux_adc_channel--;
		qg_board_open(&bus, &aux, &cfg2);
		EXPECT(aux.writer && qg_temperature(&aux, 0x4a) == QG_NO_TEMP && !spmi.writes);
		if (verify) {
			/* Start a fresh sweep after the deliberate unavailable-route probe above. */
			EXPECT(bus.issue_count == 1 && !strcmp(bus.issues[0].operation, "route"));
			bus.issue_count = 0;
			bool success = TEST("setup-drop");
			setup_mismatch = TEST("setup-mismatch");
			enable_drop = TEST("enable-drop");
			restore_drop = TEST("restore-drop");
			setup_drops = success ? 2 : TEST("setup-lost") ? 3 : 0;
			int value = qg_nvm_temperature(&bus, 0x52);
			EXPECT(bus.preflight_retries == (setup_drops ? 2 : 0) && !spmi.drop_reads);
			EXPECT(value == (success ? qg_board_ntc(0x2d00) : QG_NO_TEMP));
			EXPECT(bus.adc_fault == !success && bus.issue_count == (success ? 0u : 1u));
			EXPECT(triggers == (success || restore_drop ? 1u : 0u));
			EXPECT(adc.writes == (triggers ? 7u : enable_drop ? 6u : 5u));
			EXPECT(adc.reg[0x44] == 0x4b && adc.reg[0x45] == 1 && !adc.reg[0x46]);
			EXPECT(pin.reg[0x46] == 0x80 && pin.writes == 2);
			if (!success) {
				EXPECT(!strcmp(bus.issues[0].operation, "readback"));
				EXPECT(!strcmp(bus.issues[0].reason, setup_mismatch ? "mismatch" : SPMI_SAYS_DROPPED));
				unsigned before = spmi.transfers;
				EXPECT(qg_nvm_temperature(&bus, 0x52) == QG_NO_TEMP && spmi.transfers == before);
			}
			EXPECT(!held && !bad && !spmi.denied && !spmi.elsewhere);
			return 0;
		}
		if (TEST("snapshot") || inject) {
			int32_t t[4];
			uint64_t stamp;
			battery_local = true;
			battery_qg = bus;
			battery_aux = aux;
			battery_cooling = &cfg2;
			EXPECT(!hakios_battery_qg_snapshot(t, &stamp) && !stamp);
			EXPECT(hakios_battery_qg_usb() == -1);
			aux_adc.reg[0x51] = 0x22;
			unsigned before = spmi.transfers;
			battery_qg_poll();
			EXPECT(spmi.transfers - before == 84 && spmi.writes == 30 && !logged("qg: ADC5 "));
			EXPECT(hakios_battery_qg_snapshot(t, &stamp) && stamp && hakios_battery_qg_ready());
			EXPECT(hakios_battery_qg_usb() == 1 && !battery_charging);
			EXPECT(t[0] == qg_ntc(0x2d00) && t[1] == qg_board_ntc(0x2d00));
			EXPECT(t[2] == qg_board_ntc(0x2200) && t[3] == qg_board_ntc(0x2200));
			if (inject) {
				nvm_timeout = TEST("nvm-timeout") || TEST("dual-fault");
				pin_mismatch = TEST("pin-mismatch") || TEST("dual-fault");
				pin_drop = TEST("pin-drop");
				before = spmi.transfers;
				battery_qg_poll();
				/* A timeout uses 80 status reads instead of one status and one data read. */
				EXPECT(spmi.transfers - before == (nvm_timeout ? 162u : 84u) && spmi.writes == 60);
				EXPECT(battery_qg.adc_fault && !battery_aux.adc_fault);
				EXPECT(!hakios_battery_qg_snapshot(t, &stamp) && !stamp && !hakios_battery_qg_ready());
				for (unsigned i = 0; i < 4; i++) EXPECT(t[i] == QG_NO_TEMP);
				EXPECT(logged("primary nvm input 0x52 adc-poll reg 0x8 wait: timeout") == nvm_timeout);
				EXPECT(logged("primary nvm input 0x52 pin-restore reg 0x46 readback: mismatch") == pin_mismatch);
				EXPECT(logged("primary nvm input 0x52 pin-restore reg 0x46 readback: " SPMI_SAYS_DROPPED) == pin_drop);
				EXPECT(report.temperature_hundredths == qg_ntc(0x2d00) * 10); /* independent cell */
				before = spmi.transfers;
				battery_qg_poll();
				EXPECT(spmi.transfers - before == 43 && adc.writes == 28 && pin.writes == 4);
				EXPECT(!battery_qg.issue_count && !hakios_battery_qg_snapshot(t, &stamp) && !stamp);
				/* BoardBattery.cpp removes the property on this invalidation signal. */
				EXPECT(reports == 3 && report.temperature_hundredths == QG_NO_TEMP * 10);
				EXPECT(!bad && !held && !spmi.denied && !spmi.elsewhere);
				return 0;
			}
			uint64_t first = stamp;
			nanoseconds_to_absolutetime(10ULL * NSEC_PER_SEC, &advance);
			EXPECT(hakios_battery_qg_usb() == -1);
			EXPECT(!hakios_battery_qg_snapshot(t, &stamp) && !stamp && !hakios_battery_qg_ready());
			for (unsigned i = 0; i < 4; i++) EXPECT(t[i] == QG_NO_TEMP);
			adc.reg[0x51] = 0x18; /* fresh, but too warm to pass the readiness check */
			usb.reg[0x10] = 0;
			battery_qg_poll();
			EXPECT(hakios_battery_qg_usb() == 0);
			usb.reg[0x10] = 0x10;
			EXPECT(hakios_battery_qg_snapshot(t, &stamp) && stamp > first && t[0] > 450);
			EXPECT(!hakios_battery_qg_ready());
			aux_adc.reg[0x51] = 0xff;
			battery_qg_poll();
			EXPECT(!hakios_battery_qg_snapshot(t, &stamp) && !stamp && !hakios_battery_qg_ready());
			EXPECT(logged("secondary quiet input 0x4d adc-data reg 0x50 scale: out of range"));
			EXPECT(logged("secondary lcd input 0x4f adc-data reg 0x50 scale: out of range"));
			EXPECT(!bad && !held && !spmi.denied && !spmi.elsewhere);
			puts("snapshot ok");
			return 0;
		}
		EXPECT(qg_temperature(&bus, 0x4d) == QG_NO_TEMP && !spmi.writes);
		EXPECT(qg_temperature(&bus, 0x52) == qg_board_ntc(0x2d00));
		EXPECT(adc.reg[0x44] == 0x4b && adc.reg[0x45] == 1 && !adc.reg[0x46] && spmi.writes == 7);
		EXPECT(qg_temperature(&aux, 0x4d) == qg_board_ntc(0x2d00));
		EXPECT(qg_temperature(&aux, 0x4f) == qg_board_ntc(0x2d00));
		EXPECT(aux_adc.reg[0x44] == 0x55 && !aux_adc.reg[0x45] && !aux_adc.reg[0x46] && spmi.writes == 21);
		aux_adc.reg[0x45] = 1;
		EXPECT(qg_temperature(&aux, 0x4d) == QG_NO_TEMP && spmi.writes == 21);
		pin.reg[0x42] = 3;
		EXPECT(qg_nvm_temperature(&bus, 0x52) == QG_NO_TEMP && spmi.writes == 21);
		pin.reg[0x42] = 4;
		EXPECT(qg_nvm_temperature(&bus, 0x52) == qg_board_ntc(0x2d00));
		EXPECT(pin.reg[0x46] == 0x80 && pin.writes == 2 && spmi.writes == 30);
		stuck = 1;
		EXPECT(qg_nvm_temperature(&bus, 0x52) == QG_NO_TEMP && bus.adc_fault);
		EXPECT(pin.reg[0x46] == 0x80 && pin.writes == 4 && spmi.writes == 39);
		EXPECT(qg_board_ntc(937 * 0x70e4 / 1875) == 250 && qg_board_ntc(467 * 0x70e4 / 1875) == 500);
		EXPECT(qg_board_ntc(0) == QG_NO_TEMP && qg_board_ntc(0xffff) == QG_NO_TEMP);
		EXPECT(!bad && !held && !spmi.denied && !spmi.elsewhere);
		puts("nvm ok");
		return 0;
	}
	if (TEST("owner") || TEST("missing") || TEST("wrong_mux") || TEST("wrong_channel")) {
		EXPECT(!opened);
	} else {
		EXPECT(opened);
		EXPECT(!qg_set(&bus, 0x43, 0, false) && !qg_set(&bus, 0x44, 0x4c, false));
		if (TEST("no_writer")) EXPECT(!qg_set(&bus, 0x44, 0x4a, false));
		EXPECT(!spmi.writes);
		if (TEST("publish")) {
			battery_local = true;
			battery_qg = bus;
			battery_qg_poll();
			EXPECT(reports == 1 && !other_reports && !battery_source_dsp && !shared_battery);
			EXPECT(report.size == sizeof(report) && report.present && report.external && report.status == 3);
			EXPECT(report.voltage_uv == 3986000 && report.current_ua == -1250000);
			EXPECT(report.temperature_hundredths == qg_ntc(0x2d00) * 10);
			EXPECT(report.percent_hundredths == -1 && report.minutes_to_empty == BAT_TIME_OFF);
			EXPECT(battery_soc_percent == -1 && battery_shown_tenths == -1);
			gauge.reg[0xc3] = 0xf0;
			battery_qg_poll();
			EXPECT(reports == 2 && report.current_ua == 1250000 && report.status == 1);
			uint64_t stamp = battery_fresh_at;
			changing = true;
			battery_qg_poll();
			EXPECT(reports == 3 && !report.present && !hakios_battery_qg_ready());
			EXPECT(battery_fresh_at == stamp && battery_failures == 1);
			changing = false;
			battery_source_dsp = 1;
			battery_qg_poll();
			EXPECT(reports == 3 && !other_reports && battery_fresh_at == stamp);
			EXPECT(!bad && !held && !spmi.denied && !spmi.elsewhere);
			puts("publish ok");
			return 0;
		}
		if (TEST("dropped")) spmi.drop_reads = 1;
		if (TEST("lost_reads")) spmi.drop_reads = QG_MAX_ATTEMPTS + 1;
		if (TEST("silent")) gauge.silent = true;
		bus.issue_count = 0;
		bool ok = qg_sample(&bus, &sample);
		if (TEST("subtype") || TEST("invalid_i") || TEST("invalid_v") || TEST("small") ||
		    TEST("unplugged") || changing || TEST("lost_reads") || TEST("silent")) {
			EXPECT(!ok && sample.mv == -1 && sample.tenths == QG_NO_TEMP && !spmi.writes);
			EXPECT(sample.problem && sample.field);
			EXPECT(sample.attempts == (changing || TEST("lost_reads") ? QG_MAX_ATTEMPTS : 1));
			if (changing) EXPECT(pairs == QG_MAX_ATTEMPTS * 2 && !strcmp(sample.problem, "changed between reads"));
			if (TEST("lost_reads")) EXPECT(spmi.drop_reads == 1 && !strcmp(sample.problem, SPMI_SAYS_DROPPED));
			if (TEST("silent")) EXPECT(!strcmp(sample.problem, SPMI_SAYS_FAILED));
		} else {
			EXPECT(ok && sample.usb && sample.state == 7 && sample.mv == 3986);
			EXPECT(sample.ma == (TEST("negative") ? -625 : 1250));
			EXPECT(!sample.problem && sample.attempts == (unstable || TEST("dropped") ? 2 : 1));
			if (TEST("therm") || stuck || lost || TEST("invalid_temp") || unstable || TEST("dropped")) {
				EXPECT(spmi.writes == 7 && !adc.reg[0x46] && adc.reg[0x44] == 0x4b);
				EXPECT(adc.reg[0x45] == (lost ? 2 : 1));
				if (stuck || lost) {
					EXPECT(bus.adc_fault && sample.tenths == QG_NO_TEMP);
					battery_qg_issues(&bus);
					EXPECT(logged(stuck ? "primary cell input 0x4a adc-poll reg 0x8 wait: timeout" :
					    "primary cell input 0x4a adc-restore reg 0x45 readback: mismatch"));
					EXPECT(qg_sample(&bus, &sample) && spmi.writes == 7);
				} else if (!TEST("invalid_temp")) {
					EXPECT(sample.tenths > 300 && sample.tenths < 360);
				} else {
					EXPECT(sample.tenths == QG_NO_TEMP);
				}
			} else {
				EXPECT(!spmi.writes && sample.tenths == QG_NO_TEMP);
			}
		}
	}
	EXPECT(qg_ntc(0) == QG_NO_TEMP && qg_ntc(0xffff) == QG_NO_TEMP);
	EXPECT(!bad && !held && !spmi.denied && !spmi.elsewhere && !gauge.writes && !charger.writes && !usb.writes);
	printf("%-20s ok\n", argv[1]);
	return 0;
}
