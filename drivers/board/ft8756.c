/*
 * FocalTech FT8756, a flashless controller sharing the display's reset.
 * Adapted from teamdevds' HakiOS FT8756 port (2feb2c868b0c, APSL-2.0)
 * and the original Darwin 16.5 work it credits. Protocol reference:
 * MiCode Xiaomi_Kernel_OpenSource, drivers/input/touchscreen/ft8756_spi.
 *
 * Use the four board-selected SPI pads with the panel already powered.
 * Never toggle reset or change power rails. Boot ROM downloads go to the
 * controller's volatile memory. Keep the firmware in the local RAM disk.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <sys/board/input.h>
#include <sys/systm.h>

#include "kernel.h"
#include "board.h"
#include "tiled_tlmm.h"
#include "mmio.h"
#include "log.h"

extern const uint8_t *hakios_image_file(const char *, const char *, uint64_t *, int *);

static const struct hakios_touch_spi *wiring;
static bool leaving, busy, took_pins, took_irq;
static vm_offset_t spi_pins[4], int_pin;
static uint32_t saved_cfg[4], saved_level[4], saved_irq;
static const uint8_t *firmware;
static uint64_t firmware_length;

enum { PIN_MISO, PIN_MOSI, PIN_CLK, PIN_CS };
#define PIN_REGS(n) spi_pins[n]
#define exiting() __atomic_load_n(&leaving, __ATOMIC_SEQ_CST)

HAKIOS_DEFINE_SAY(!exiting() && ml_get_interrupts_enabled())
#define printf say

static void
sleep_ms(uint32_t ms)
{
	if (!exiting()) delay_for_interval(ms, NSEC_PER_MSEC);
}

static bool
map_pins(const struct hakios_board *b)
{
	const struct hakios_touch_spi *t = &b->touch_spi;
	vm_offset_t addr[6];

	if (!t->firmware || !*t->firmware || t->max_frequency < 1000000 ||
	    t->coordinates[0] < 2 || t->coordinates[1] < 2 ||
	    t->coordinates[0] > 4096 || t->coordinates[1] > 4096) {
		return false;
	}
	for (unsigned i = 0; i < 6; i++) {
		unsigned pin = i < 4 ? t->pins[i] : i == 4 ? t->interrupt : t->reset;
		addr[i] = hakios_tiled_gpio(&b->tiled_pins, pin);
		if (!addr[i]) return false;
		for (unsigned j = 0; j < i; j++) {
			if (addr[i] == addr[j]) return false;
		}
	}
	/* The sixth address (reset) is checked for conflicts and never mapped. */
	for (unsigned i = 0; i < 4; i++) {
		spi_pins[i] = ml_io_map(addr[i], 0x1000);
		if (!spi_pins[i]) return false;
	}
	int_pin = ml_io_map(addr[4], 0x1000);
	wiring = t;
	return int_pin != 0;
}

/* function 0 (a GPIO), no pull, drive strength in mA, direction */
static void
pin_configure(vm_offset_t regs, unsigned ma, bool output)
{
	wr(regs, (ma / 2 - 1) << 6 | (output ? 1u << 9 : 0));
}

static void
pin_set(unsigned pin, bool high)
{
	wr(PIN_REGS(pin) + 4, high ? 2 : 0);
}

static bool
pin_get(unsigned pin)
{
	return rd(PIN_REGS(pin) + 4) & 1;
}

/*
 * The chip says it has a report by pulling its line low, briefly: a look at the line every few
 * milliseconds misses most of those, and with them the reports that a finger went down or came
 * up. So the pin controller is to catch the falling edge itself and hold on to it in the pin's
 * interrupt status (TLMM, pinctrl-msm.c: msm_gpio_irq_set_type; raw status kept, the interrupt
 * itself left off: nothing reaches a processor), which is looked at and cleared here.
 */
#define TLMM_INTR_CFG           0x8
#define TLMM_INTR_STATUS        0xc
#define TLMM_INTR_FALLING       (1u << 1 | 2u << 2 | 1u << 4 | 3u << 5) /* polarity, edge, raw status, to the apps processors */

static void
interrupt_catch(void)
{
	saved_irq = rd(int_pin + TLMM_INTR_CFG);
	__atomic_store_n(&took_irq, true, __ATOMIC_RELEASE);
	wr(int_pin + TLMM_INTR_CFG, TLMM_INTR_FALLING);
	wr(int_pin + TLMM_INTR_STATUS, 0);
}

static bool
interrupt_pending(void)
{
	bool caught = rd(int_pin + TLMM_INTR_STATUS) & 1;

	if (caught) {
		wr(int_pin + TLMM_INTR_STATUS, 0);
	}
	return caught || !(rd(int_pin + 4) & 1);
}

/* ---- SPI by hand -------------------------------------------------------------------------------------- */

static void
spi_init(void)
{
	for (unsigned i = 0; i < 4; i++) {
		saved_cfg[i] = rd(PIN_REGS(i));
		saved_level[i] = rd(PIN_REGS(i) + 4) & 2;
	}
	__atomic_store_n(&took_pins, true, __ATOMIC_RELEASE);
	pin_set(PIN_CS, true);          /* the level first, so that a pin never drives the wrong one */
	pin_set(PIN_CLK, false);
	pin_set(PIN_MOSI, false);
	pin_configure(PIN_REGS(PIN_CS), 6, true);
	pin_configure(PIN_REGS(PIN_CLK), 6, true);
	pin_configure(PIN_REGS(PIN_MOSI), 6, true);
	pin_configure(PIN_REGS(PIN_MISO), 2, false);
	/* (the interrupt line is only read: its pull stays as the firmware set it up for the panel) */
}

/*
 * The clock's half periods are waited for by watching the time, not by sleeping: delay_for_interval() of 1 us
 * puts the thread to sleep and wakes it through the timers, which takes tens of microseconds, and a report is
 * some 70 bytes, over a thousand half periods -- tens of milliseconds a report, which is what made the touch
 * screen lag. Spinning, a half period is SPI_HALF_NS: about 1 MHz, an eighth of the 8 MHz the device tree
 * allows (spi-max-frequency), a report in well under a millisecond.
 */
#define SPI_HALF_NS             500

static void
spin_ns(uint64_t ns)
{
	uint64_t until;

	nanoseconds_to_absolutetime(ns, &until);
	until += mach_absolute_time();
	while (mach_absolute_time() < until) {
	}
}

/* mode 0: data out while the clock is low, sampled as it rises */
static void
spi_transfer(const uint8_t *tx, uint8_t *rx, uint32_t length)
{
	pin_set(PIN_CS, false);
	spin_ns(2000);
	for (uint32_t i = 0; i < length && !exiting(); i++) {
		uint8_t out = tx[i], in = 0;

		for (int bit = 7; bit >= 0; bit--) {
			pin_set(PIN_MOSI, out >> bit & 1);
			spin_ns(SPI_HALF_NS);
			pin_set(PIN_CLK, true);
			spin_ns(SPI_HALF_NS);
			in = (uint8_t)(in << 1 | pin_get(PIN_MISO));
			pin_set(PIN_CLK, false);
		}
		rx[i] = in;
	}
	spin_ns(2000);
	pin_set(PIN_CS, true);
}

/* ---- FTS frames ------------------------------------------------------------------------------------- */

#define FTS_HEADER              4       /* address, control, length (2) */
#define FTS_DUMMY               3
#define FTS_WRITE               0x00
#define FTS_READ_CRC            0xa0
#define FTS_CS_HIGH_US          150     /* between frames (CS_HIGH_DELAY) */
#define FTS_PACKET              (32 * 1024 - 16)        /* FTS_FLASH_PACKET_LENGTH_SPI */

static uint8_t frame_tx[FTS_HEADER + FTS_DUMMY + 1 + FTS_PACKET + 2];
static uint8_t frame_rx[sizeof(frame_tx)];

/* CRC-16/Kermit, as the chip puts after the data it is read */
static uint16_t
fts_crc(const uint8_t *data, uint32_t length)
{
	uint16_t crc = 0xffff;

	for (uint32_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

/* fts_write(): buf[0] is the address, the rest data; one byte alone is a four-byte frame */
static bool
fts_write(const uint8_t *buf, uint32_t length)
{
	uint32_t data = length - 1, total = FTS_HEADER;

	if (length == 0 || data > 1 + FTS_PACKET) {
		return false;
	}
	memset(frame_tx, 0, FTS_HEADER + FTS_DUMMY + data);
	frame_tx[0] = buf[0];
	frame_tx[1] = FTS_WRITE;
	frame_tx[2] = (uint8_t)(data >> 8);
	frame_tx[3] = (uint8_t)data;
	if (data > 0) {
		total += FTS_DUMMY;
		memcpy(frame_tx + total, buf + 1, data);
		total += data;
	}
	for (int attempt = 0; attempt < 3 && !exiting(); attempt++) {
		spi_transfer(frame_tx, frame_rx, total);
		spin_ns(FTS_CS_HIGH_US * 1000ull);       /* (at least this long: a sleep would oversleep it, and the report waits) */
		if (!(frame_rx[3] & 0xa0)) {
			return true;
		}
	}
	return false;
}

static bool
fts_read(uint8_t address, uint8_t *data, uint32_t length)
{
	const uint32_t offset = FTS_HEADER + FTS_DUMMY;
	uint32_t total = offset + length + 2;

	if (length == 0 || length > sizeof(frame_tx) - offset - 2) {
		return false;
	}
	for (int attempt = 0; attempt < 3 && !exiting(); attempt++) {
		memset(frame_tx, 0, total);
		frame_tx[0] = address;
		frame_tx[1] = FTS_READ_CRC;
		frame_tx[2] = (uint8_t)(length >> 8);
		frame_tx[3] = (uint8_t)length;
		spi_transfer(frame_tx, frame_rx, total);
		spin_ns(FTS_CS_HIGH_US * 1000ull);       /* (at least this long: a sleep would oversleep it, and the report waits) */
		if (!(frame_rx[3] & 0xa0) &&
		    fts_crc(frame_rx + offset, length) == (uint16_t)(frame_rx[offset + length] | frame_rx[offset + length + 1] << 8)) {
			memcpy(data, frame_rx + offset, length);
			return true;
		}
	}
	return false;
}

/* MiCode gram-q-oss ft8756_spi/focaltech_ex_mode.c, MODE_CHARGER.
 * This is a volatile setting in the touch controller. After loading
 * firmware, or on USB changes, read it before writing and verify it.
 * Unknown states leave the controller alone. */
struct ft_usb_mode {
	int requested;
	unsigned remaining;
};

static void
sync_usb_mode(struct ft_usb_mode *state, int usb, bool (*read_reg)(uint8_t, uint8_t *, uint32_t),
    bool (*write_reg)(const uint8_t *, uint32_t))
{
	if (usb != 0 && usb != 1) return;
	if (state->requested != usb) {
		state->requested = usb;
		state->remaining = 3;
	}
	if (!state->remaining) return;
	state->remaining--;
	const uint8_t cmd[] = { 0x8b, (uint8_t)usb };
	uint8_t current;
	if (read_reg(cmd[0], &current, 1) && current <= 1) {
		bool changed = current != cmd[1];
		if (!changed || (write_reg(cmd, sizeof(cmd)) && read_reg(cmd[0], &current, 1) && current == cmd[1])) {
			state->remaining = 0;
			printf("ft8756: USB mode %u verified (%s)\n", current, changed ? "updated" : "unchanged");
			return;
		}
	}
	if (!state->remaining) printf("ft8756: USB mode %d unconfirmed\n", usb);
}

static bool
fts_chip_id(uint8_t *high, uint8_t *low)
{
	return fts_read(0xa3, high, 1) && fts_read(0x9f, low, 1);
}

/* ---- loading the firmware (focaltech_flash.c, fts_fw_recovery with the FT8756's settings) ----------------- */

#define FW_APP_INFO             0x100   /* code length / 2 and its complement, then at +8 the constants' */
#define FW_DRAM_OFFSET            0xd00000
#define FW_ECC_LENGTH           32766   /* ecclen_max */
#define FW_ECC_OK               0xa5    /* eccok_val */

static uint16_t
fw_length_at(const uint8_t *fw, uint32_t offset)
{
	uint16_t length = (uint16_t)(fw[offset] << 8 | fw[offset + 1]);
	uint16_t complement = (uint16_t)(fw[offset + 2] << 8 | fw[offset + 3]);

	return (uint16_t)(length + complement) == 0xffff ? length : 0;
}

/* fts_ecc_cal_host(): over big-endian 16-bit words, polynomial 0x8408, from 0 */
static uint16_t
fw_ecc_host(const uint8_t *data, uint32_t length)
{
	uint16_t ecc = 0;

	for (uint32_t i = 0; i < length; i += 2) {
		ecc ^= (uint16_t)(data[i] << 8 | data[i + 1]);
		for (int bit = 0; bit < 16; bit++) {
			ecc = (ecc & 1) ? (uint16_t)((ecc >> 1) ^ 0x8408) : (uint16_t)(ecc >> 1);
		}
	}
	return ecc;
}

/* fts_ecc_cal_tp(): the ROM works out the ECC of what it holds (0xcc), says when (0xce), and what (0xcd) */
static bool
fw_ecc_chip(uint32_t address, uint32_t length, uint16_t *ecc)
{
	uint8_t cmd[7] = { 0xcc, (uint8_t)(address >> 16), (uint8_t)(address >> 8), (uint8_t)address,
		           (uint8_t)(length >> 16), (uint8_t)(length >> 8), (uint8_t)length };
	uint8_t value[2] = { 0, 0 };
	int i;

	if (!fts_write(cmd, sizeof(cmd))) {
		return false;
	}
	sleep_ms(2);
	for (i = 0; i < 100; i++) {
		if (!fts_read(0xce, value, 1)) {
			return false;
		}
		if (value[0] == FW_ECC_OK) {
			break;
		}
		sleep_ms(1);
	}
	if (i == 100 || !fts_read(0xcd, value, 2)) {
		return false;
	}
	*ecc = (uint16_t)(value[0] << 8 | value[1]);
	return true;
}

/* fts_dpram_write() then fts_ecc_check(): in packets to `base`, the check over what was written */
static bool
fw_write_checked(const char *what, uint32_t base, const uint8_t *data, uint32_t length)
{
	static uint8_t cmd[1 + FTS_PACKET];

	for (uint32_t offset = 0; offset < length; offset += FTS_PACKET) {
		uint32_t n = MIN(length - offset, FTS_PACKET), address = base + offset;
		uint8_t at[4] = { 0xad, (uint8_t)(address >> 16), (uint8_t)(address >> 8), (uint8_t)address };

		cmd[0] = 0xae;
		memcpy(cmd + 1, data + offset, n);
		if (!fts_write(at, sizeof(at)) || !fts_write(cmd, 1 + n)) {
			printf("ft8756: %s: writing at %#x failed\n", what, address);
			return false;
		}
	}
	/* (Xiaomi's driver checks the constants at address 0 too, not at their base: as it does) */
	for (uint32_t offset = 0; offset < length; offset += FW_ECC_LENGTH) {
		uint32_t n = MIN(length - offset, FW_ECC_LENGTH);
		uint16_t chip = 0, host = fw_ecc_host(data + offset, n);

		if (!fw_ecc_chip(offset, n, &chip)) {
			printf("ft8756: %s: the chip did not work out its ECC at %#x\n", what, offset);
			return false;
		}
		if (chip != host) {
			printf("ft8756: %s: ECC %04x, not %04x, at %#x\n", what, chip, host, offset);
			return false;
		}
	}
	return true;
}

static bool
fw_layout(const uint8_t *fw, uint64_t size, uint32_t *code, uint32_t *constants)
{
	if (!fw || size < 0x120 || size > 0x40000) return false;
	*code = (uint32_t)fw_length_at(fw, FW_APP_INFO) * 2;
	*constants = (uint32_t)fw_length_at(fw, FW_APP_INFO + 8) * 2;
	if (!*constants && (fw[FW_APP_INFO + 8] || fw[FW_APP_INFO + 9] ||
	    fw[FW_APP_INFO + 10] != 0xff || fw[FW_APP_INFO + 11] != 0xff)) return false;
	return *code >= 0x120 && *code + *constants <= size;
}

static bool
fw_load(void)
{
	const uint8_t *fw = firmware;
	uint8_t id[2] = { 0, 0 }, state = 0, start = 0x08;
	uint32_t code, constants;

	if (!fw_layout(fw, firmware_length, &code, &constants)) {
		printf("ft8756: no valid local image in fw/%s\n", wiring->firmware);
		return false;
	}
	/* fts_fw_recovery(): the boot ROM's ID, and its state register saying it waits for a download */
	if (!fts_read(0x90, id, 2) || !fts_read(0xd0, &state, 1) || id[0] != 0x87 || id[1] != 0x56 || state != 1) {
		printf("ft8756: not the boot ROM waiting for firmware (boot ID %02x %02x, state %02x)\n", id[0], id[1], state);
		return false;
	}
	printf("ft8756: loading the firmware: %u bytes of code, %u of constants\n", code, constants);
	if (!fw_write_checked("code", 0, fw, code) ||
	    (constants != 0 && !fw_write_checked("constants", FW_DRAM_OFFSET, fw + code, constants))) {
		return false;
	}
	if (!fts_write(&start, 1)) {
		printf("ft8756: the start command was not taken\n");
		return false;
	}
	sleep_ms(10);
	return true;
}

/* the firmware running: the chip ID 87 56; in the boot ROM it reads ef ef, and then it is loaded */
static bool
chip_ready(void)
{
	uint8_t high = 0, low = 0;

	if (!fts_chip_id(&high, &low)) {
		printf("ft8756: no answer on SPI (GPIO %u-%u)\n", wiring->pins[PIN_MISO], wiring->pins[PIN_CS]);
		return false;
	}
	if (high == 0x87 && low == 0x56) {
		return true;
	}
	if (high != 0xef || low != 0xef) {
		printf("ft8756: chip ID %02x %02x, neither the FT8756 (87 56) nor its boot ROM (ef ef)\n", high, low);
		return false;
	}
	for (int attempt = 0; attempt < 3 && !exiting(); attempt++) {
		if (!fw_load()) {
			continue;
		}
		for (int i = 0; i < 40; i++) {
			if (fts_chip_id(&high, &low) && high == 0x87 && low == 0x56) {
				printf("ft8756: the firmware runs\n");
				return true;
			}
			sleep_ms(25);
		}
		printf("ft8756: loaded, but the chip ID is still %02x %02x\n", high, low);
	}
	return false;
}

/* ---- reports ---------------------------------------------------------------------------------------- */

#define MAX_POINTS              10
#define REPORT_LENGTH           (2 + 6 * MAX_POINTS)
#define SCREEN_WIDTH            (wiring->coordinates[0])
#define SCREEN_HEIGHT           (wiring->coordinates[1])
#define EVENT_UP                1
#define MAX_MISSED_REPORTS      8

struct ft8756_contact {
	bool down;
	uint32_t x, y;
};

static struct ft8756_contact contact[MAX_POINTS];
static uint64_t reports_read, reports_bad, contacts_down, contacts_up, contacts_move;
/* Aggregate only, emitted once at quiesce. A repeat means the active set
 * and all coordinates were unchanged. No packet contents or timing. */
static uint64_t reads_irq, reads_active, reads_idle, failed_reads, ff_headers;
static uint64_t repeated_scans, movement_scans, multiple_moves;
static unsigned peak_contacts, missed;

/* Drop departed contacts before adding their replacements. The input
 * queue counts fingers at each event, including during a change of IDs. */
static void
release_missing(const struct ft8756_contact *next)
{
	for (unsigned id = 0; id < MAX_POINTS; id++) {
		if (contact[id].down && (!next || !next[id].down)) {
			contact[id].down = false;
			contacts_up++;
			hakios_touch_post(HAKIOS_TOUCH_UP, id, contact[id].x, contact[id].y);
		}
	}
}

/* NULL: the SPI read failed. False: the chip has lost its firmware. */
static bool
report_decode(const uint8_t *r)
{
	struct ft8756_contact next[MAX_POINTS] = { 0 };
	struct hakios_touch changes[MAX_POINTS];
	unsigned slots = 0, seen = 0, active = 0, count = 0;
	uint64_t prior_up = contacts_up, prior_moves = contacts_move;

	if (!r) goto invalid;
	if (r[1] == 0xef && r[2] == 0xef && (r[0] == 0xef || r[3] == 0xef)) {
		missed = 0;
		release_missing(NULL);
		return false;
	}
	if ((r[0] & 0xf0) != 0x90 || (r[1] & 0x0f) > MAX_POINTS) {
		goto invalid;
	}
	/* As in the Gram driver, the first unused slot terminates the
	 * list. Bytes beyond it may be left over from an older scan. */
	for (unsigned i = 0; i < MAX_POINTS; i++) {
		const uint8_t *p = r + 2 + 6 * i;
		unsigned event = p[0] >> 6, id = p[2] >> 4;
		uint32_t x = (uint32_t)(p[0] & 0x0f) << 8 | p[1], y = (uint32_t)(p[2] & 0x0f) << 8 | p[3];

		if (id >= MAX_POINTS) break;
		if (event == 3 || (seen & (1u << id))) goto invalid;
		seen |= 1u << id;
		slots++;
		if (event == EVENT_UP) continue;
		if (x >= SCREEN_WIDTH || y >= SCREEN_HEIGHT) goto invalid;
		next[id].down = true;
		next[id].x = x * 65535 / (SCREEN_WIDTH - 1);
		next[id].y = y * 65535 / (SCREEN_HEIGHT - 1);
		active++;
	}
	/* UP records may still occupy slots when the count is zero. */
	if (active > (r[1] & 0x0f) || (r[1] & 0x0f) > slots) goto invalid;
	missed = 0;
	reports_read++;
	release_missing(next);
	for (unsigned id = 0; id < MAX_POINTS; id++) {
		if (!next[id].down) continue;
		uint32_t x = next[id].x, y = next[id].y;
		if (contact[id].down && contact[id].x == x && contact[id].y == y) continue;
		uint32_t type = contact[id].down ? HAKIOS_TOUCH_MOVE : HAKIOS_TOUCH_DOWN;
		if (type == HAKIOS_TOUCH_MOVE) contacts_move++;
		else contacts_down++;
		changes[count++] = (struct hakios_touch){ .type = type, .finger = id, .x = x, .y = y };
		contact[id] = next[id];
	}
	if (active && !count && contacts_up == prior_up) repeated_scans++;
	if (contacts_move != prior_moves) movement_scans++;
	if (contacts_move - prior_moves > 1) multiple_moves++;
	if (count) hakios_touch_post_frame(changes, count);
	if (active > peak_contacts) peak_contacts = active;
	return true;

invalid:
	if (!r) failed_reads++;
	else if (r[0] == 0xff && r[1] == 0xff) ff_headers++;
	/* A CRC-valid but malformed response (often ff ff) must not
	 * restart the grace period and keep stale fingers down forever. */
	if (reports_bad++ < 5 && r) {
		printf("ft8756: a report starting %02x %02x\n", r[0], r[1]);
	}
	if (missed < MAX_MISSED_REPORTS && ++missed == MAX_MISSED_REPORTS) release_missing(NULL);
	return true;
}

static void
restore_pins(void)
{
	if (__atomic_exchange_n(&took_irq, false, __ATOMIC_ACQ_REL)) {
		wr(int_pin + TLMM_INTR_CFG, saved_irq);
	}
	if (__atomic_exchange_n(&took_pins, false, __ATOMIC_ACQ_REL)) {
		pin_set(PIN_CS, true);
		for (unsigned i = 0; i < 4; i++) {
			wr(PIN_REGS(i) + 4, saved_level[i]);
			wr(PIN_REGS(i), saved_cfg[i]);
		}
	}
}

static bool
begin_transfer(void)
{
	__atomic_store_n(&busy, true, __ATOMIC_SEQ_CST);
	if (exiting()) {
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		return false;
	}
	return true;
}

static void
touch_thread(__unused void *arg, __unused wait_result_t result)
{
	uint32_t code, constants;
	struct ft_usb_mode mode = { .requested = -1 };

	firmware = hakios_image_file("fw", wiring->firmware, &firmware_length, NULL);
	if (!fw_layout(firmware, firmware_length, &code, &constants)) {
		printf("ft8756: missing or invalid local firmware fw/%s, pins untouched\n", wiring->firmware);
		goto done;
	}
	if (!begin_transfer()) goto done;
	spi_init();
	if (!chip_ready()) {
		printf("ft8756: no touch screen\n");
		goto done;
	}
	/* After the boot ID changes the report buffer can still be uninitialized.
	 * Let the first scans finish before arming the falling edge detector. */
	sleep_ms(100);
	if (exiting()) goto done;
	interrupt_catch();
	printf("ft8756: touch screen ready (%u x %u)\n", SCREEN_WIDTH, SCREEN_HEIGHT);
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
	for (unsigned tick = 1; !exiting(); tick++) {
		bool active = false;
		for (unsigned id = 0; id < MAX_POINTS; id++) active |= contact[id].down;
		/* Never hold a transfer open while acquiring the battery lock.
		 * Defer changes until contacts are up and there is no IRQ. */
		int usb = !active && tick % 100 == 1 ? hakios_battery_qg_usb() : -1;
		if (!begin_transfer()) break;
		/* A periodic idle poll also checks that the controller is still
		 * responding, independently of the interrupt routing. */
		bool pending = interrupt_pending();
		if (pending || active || !(tick % 100)) {
			uint8_t packet[REPORT_LENGTH];

			if (pending) reads_irq++;
			else if (active) reads_active++;
			else reads_idle++;

			bool read_ok = fts_read(0x01, packet, sizeof(packet));
			if (!report_decode(read_ok ? packet : NULL)) {
				if (!chip_ready()) break;
				mode.requested = -1;
			}
		} else if (usb >= 0) {
			sync_usb_mode(&mode, usb, fts_read, fts_write);
		}
		__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
		sleep_ms(4);
	}
done:
	if (!exiting()) {
		release_missing(NULL);
		restore_pins();
	}
	__atomic_store_n(&busy, false, __ATOMIC_SEQ_CST);
	thread_terminate(current_thread());
}

void
hakios_ft8756_init(void)
{
	int32_t enabled = 0;
	thread_t thread;
	const struct hakios_board *b = hakios_board();

	if (!b || !hakios_board_has(HAKIOS_HAS_TOUCH_FT8756) ||
	    !PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || enabled != 1) {
		return;
	}
	if (!map_pins(b)) {
		printf("ft8756: invalid or unmapped SPI wiring\n");
		return;
	}
	if (kernel_thread_start(touch_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

void
hakios_ft8756_quiesce(void)
{
	if (!wiring) return;
	__atomic_store_n(&leaving, true, __ATOMIC_SEQ_CST);
	for (unsigned i = 0; i < 100 && __atomic_load_n(&busy, __ATOMIC_SEQ_CST); i++) {
		spin_ns(1000000);
	}
	restore_pins();
	printf("ft8756: read source irq/active/idle %llu/%llu/%llu, failed %llu ff-header %llu\n",
	    reads_irq, reads_active, reads_idle, failed_reads, ff_headers);
	printf("ft8756: active repeats %llu, scans with movement %llu (multiple %llu)\n",
	    repeated_scans, movement_scans, multiple_moves);
	printf("ft8756: peak simultaneous contacts %u\n", peak_contacts);
	printf("ft8756: %llu reports %llu bad, %llu down %llu move %llu up, pins released\n",
	    reports_read, reports_bad, contacts_down, contacts_move, contacts_up);
}
