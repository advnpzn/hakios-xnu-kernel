/* FT8756 packet and pin lifecycle with synthetic data. No firmware or hardware. */
#include "fakekernel.h"
#include <unistd.h>
#include <string.h>

#define KERNEL 1
#define HAKIOS_MMIO_TEST
#pragma GCC diagnostic ignored "-Wformat"
#include "board/board.c"
#include "board/ft8756.c"
#undef printf

static struct hakios_board test_board = {
	.tiled_pins = { .bases = { 0x100000, 0x900000 }, .gpio_tiles = { 1, 2, 1, 2, 1, 2 } },
	.touch_spi = { .pins = { 3, 1, 4, 2 }, .interrupt = 5, .reset = 0, .max_frequency = 8000000,
	    .coordinates = { 800, 1280 }, .firmware = "display.bin" },
};
static unsigned mapped, writes, bad, events, last_type, last_finger, last_x, last_y;
static unsigned fingers, most_fingers;
static uint32_t registers[6][4];

int hakios_battery_qg_usb(void) { return -1; }
static unsigned mode_reads, mode_writes;
static bool ignore_write, no_read, no_write;
static uint8_t usb_mode;

static bool
mode_read(uint8_t reg, uint8_t *data, uint32_t len)
{
	if (reg != 0x8b || len != 1) bad++;
	mode_reads++;
	*data = usb_mode;
	return !no_read;
}

static bool
mode_write(const uint8_t *data, uint32_t len)
{
	if (len != 2 || data[0] != 0x8b || data[1] > 1) bad++;
	mode_writes++;
	if (!no_write && !ignore_write) usb_mode = data[1];
	return !no_write;
}

vm_offset_t
ml_io_map(vm_offset_t phys, vm_size_t size)
{
	if (size != 0x1000 || phys == 0x100000) bad++;
	mapped++;
	return phys;
}

static uint32_t *
reg_at(vm_offset_t addr)
{
	for (unsigned i = 1; i < 6; i++) {
		vm_offset_t base = hakios_tiled_gpio(&test_board.tiled_pins, i);
		if (addr >= base && addr < base + 16 && !(addr & 3)) {
			return &registers[i][(addr - base) / 4];
		}
	}
	bad++;
	return registers[0];
}

uint32_t hakios_test_rd(vm_offset_t addr) { return *reg_at(addr); }
void hakios_test_wr(vm_offset_t addr, uint32_t value) { writes++; *reg_at(addr) = value; }
void
hakios_touch_post(uint32_t type, uint32_t finger, uint32_t x, uint32_t y)
{
	events++;
	last_type = type;
	last_finger = finger;
	last_x = x;
	last_y = y;
	if (type == HAKIOS_TOUCH_DOWN) fingers++;
	if (type == HAKIOS_TOUCH_UP) fingers--;
	if (most_fingers < fingers) most_fingers = fingers;
}

static unsigned scans, last_scan;
void
hakios_touch_post_frame(const struct hakios_touch *changes, unsigned count)
{
	scans++;
	last_scan = count;
	for (unsigned i = 0; i < count; i++) {
		const struct hakios_touch *t = &changes[i];
		hakios_touch_post(t->type, t->finger, t->x, t->y);
	}
}

static void
points(uint8_t *packet, unsigned first, unsigned count)
{
	memset(packet, 0xff, REPORT_LENGTH);
	packet[0] = 0x90;
	packet[1] = count;
	for (unsigned i = 0; i < count; i++) {
		uint8_t *p = packet + 2 + 6 * i;
		p[0] = 0x80;
		p[1] = 10 + i;
		p[2] = (first + i) << 4;
		p[3] = 20;
	}
}

const uint8_t *
hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk)
{
	*size = 0;
	return NULL;
}

#define TEST(s) !strcmp(argv[1], s)
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL %s line %d %s\n", argv[1], __LINE__, #c); return 1; } } while (0)

int
main(int argc, char **argv)
{
	if (argc != 2) {
		puts("tiles overlap missing bad_frequency bad_geometry bounds pins report multi lost invalid firmware crc "
		    "stale malformed terminator replace frame usb-mode usb-fault");
		return 0;
	}
	struct hakios_board b = test_board;
	struct hakios_tiled_pins *pins = &b.tiled_pins;
	if (TEST("usb-mode") || TEST("usb-fault")) {
		struct ft_usb_mode state = { .requested = -1 };
		sync_usb_mode(&state, -1, mode_read, mode_write);
		sync_usb_mode(&state, 2, mode_read, mode_write);
		EXPECT(!mode_reads && !mode_writes);
		if (TEST("usb-fault")) {
			no_read = true;
			sync_usb_mode(&state, 1, mode_read, mode_write);
			no_read = false;
			usb_mode = 0xff;
			sync_usb_mode(&state, 1, mode_read, mode_write);
			EXPECT(!mode_writes && state.remaining == 1);
			usb_mode = 0;
			no_write = true;
			for (unsigned i = 0; i < 8; i++) sync_usb_mode(&state, 1, mode_read, mode_write);
			EXPECT(mode_writes == 1 && !state.remaining && mode_reads == 3);
			no_write = false;
			state.requested = -1;
			ignore_write = true;
			sync_usb_mode(&state, 1, mode_read, mode_write);
			EXPECT(state.remaining == 2 && mode_reads == 5 && !usb_mode);
			ignore_write = false;
		}
		sync_usb_mode(&state, 1, mode_read, mode_write);
		EXPECT(usb_mode == 1 && !state.remaining);
		unsigned before = mode_writes, reads = mode_reads;
		sync_usb_mode(&state, 1, mode_read, mode_write);
		EXPECT(mode_writes == before && mode_reads == reads);
		state.requested = -1; /* controller recovery */
		sync_usb_mode(&state, 1, mode_read, mode_write);
		EXPECT(mode_writes == before && mode_reads == reads + 1);
		sync_usb_mode(&state, 0, mode_read, mode_write);
		EXPECT(!usb_mode && mode_writes == before + 1 && !bad);
		return 0;
	}
	if (TEST("tiles")) {
		EXPECT(hakios_tiled_gpio(pins, 0) == 0x100000 && hakios_tiled_gpio(pins, 5) == 0x905000);
		EXPECT(!hakios_tiled_gpio(pins, 256) && !hakios_tiled_gpio(pins, 7));
		pins->gpio_tiles[1] = 5;
		EXPECT(!hakios_tiled_gpio(pins, 1));
		pins->bases[0]++;
		EXPECT(!hakios_tiled_gpio(pins, 0));
	} else if (TEST("firmware")) {
		uint8_t data[400] = {0};
		uint32_t code, constants;
		data[0x101] = 160; data[0x102] = 255; data[0x103] = 95;
		data[0x109] = 40; data[0x10a] = 255; data[0x10b] = 215;
		for (unsigned n = 0; n < sizeof(data); n++) EXPECT(!fw_layout(data, n, &code, &constants));
		EXPECT(fw_layout(data, sizeof(data), &code, &constants) && code == 320 && constants == 80);
		data[0x10b] ^= 1;
		EXPECT(!fw_layout(data, sizeof(data), &code, &constants));
	} else if (TEST("crc")) {
		EXPECT(fts_crc((const uint8_t *)"123456789", 9) == 0x6f91);
		EXPECT(!fts_read(0, NULL, UINT32_MAX));
		EXPECT(!fts_write(NULL, 0));
	} else if (TEST("overlap") || TEST("missing") || TEST("bad_frequency") || TEST("bad_geometry")) {
		if (TEST("overlap")) b.touch_spi.reset = 1;
		if (TEST("missing")) pins->gpio_tiles[1] = 0;
		if (TEST("bad_frequency")) b.touch_spi.max_frequency = 1;
		if (TEST("bad_geometry")) b.touch_spi.coordinates[0] = 1;
		EXPECT(!map_pins(&b) && !mapped && !writes);
	} else {
		EXPECT(map_pins(&b) && mapped == 5);
		if (TEST("pins")) {
			for (unsigned i = 1; i <= 5; i++) {
				registers[i][0] = 0x80 + i;
				registers[i][1] = 2;
			}
			registers[5][2] = 22;
			spi_init();
			interrupt_catch();
			EXPECT(registers[5][2] == TLMM_INTR_FALLING && registers[5][0] == 0x85);
			registers[5][1] = registers[5][3] = 1;
			EXPECT(interrupt_pending() && !interrupt_pending());
			hakios_ft8756_quiesce();
			EXPECT(registers[5][2] == 22);
			for (unsigned i = 1; i <= 4; i++) {
				EXPECT(registers[i][0] == 0x80 + i && registers[i][1] == 2);
			}
			unsigned before = writes;
			hakios_ft8756_quiesce();
			EXPECT(writes == before && !begin_transfer());
		} else if (TEST("frame")) {
			uint8_t packet[REPORT_LENGTH];
			points(packet, 0, MAX_POINTS);
			EXPECT(report_decode(packet) && scans == 1 && last_scan == MAX_POINTS && events == MAX_POINTS);
			for (unsigned i = 0; i < 64; i++) EXPECT(report_decode(packet));
			EXPECT(scans == 1 && events == MAX_POINTS && repeated_scans == 64 && !movement_scans);
			for (unsigned i = 0; i < MAX_POINTS; i++) packet[3 + 6*i]++;
			EXPECT(report_decode(packet) && scans == 2 && last_scan == MAX_POINTS && contacts_move == MAX_POINTS);
			packet[3]++;
			EXPECT(report_decode(packet) && scans == 3 && last_scan == 1 && last_finger == 0);
			EXPECT(movement_scans == 2 && multiple_moves == 1 && repeated_scans == 64);
			packet[1]--;
			packet[2 + 6 * (MAX_POINTS - 1)] = 0x40;
			EXPECT(report_decode(packet) && contacts_up == 1 && repeated_scans == 64);
		} else if (TEST("stale")) {
			uint8_t packet[REPORT_LENGTH], empty[REPORT_LENGTH];
			memset(empty, 0xff, sizeof(empty));
			points(packet, 0, 5);
			EXPECT(report_decode(packet) && fingers == 5);
			for (unsigned i = 1; i < MAX_MISSED_REPORTS; i++) EXPECT(report_decode(empty));
			EXPECT(events == 5 && fingers == 5);
			EXPECT(report_decode(packet) && !missed && events == 5);
			for (unsigned i = 1; i < MAX_MISSED_REPORTS; i++) EXPECT(report_decode(i % 2 ? NULL : empty));
			EXPECT(events == 5 && fingers == 5);
			EXPECT(report_decode(empty) && contacts_up == 5 && !fingers);
			EXPECT(report_decode(NULL) && events == 10);
			EXPECT(failed_reads == 5 && ff_headers == 11 && ff_headers + failed_reads == reports_bad);
			EXPECT(report_decode(packet) && fingers == 5 && !missed && contacts_down == 10);
			packet[1] = 0;
			for (unsigned i = 0; i < 5; i++) packet[2 + 6 * i] = 0x40;
			EXPECT(report_decode(packet) && !fingers && events == 20 && !missed);
		} else if (TEST("malformed")) {
			uint8_t packet[REPORT_LENGTH];
			points(packet, 9, 1);
			EXPECT(report_decode(packet) && fingers == 1);
			points(packet, 0, 5);
			packet[1] = 0;
			EXPECT(report_decode(packet) && reports_bad == 1);
			packet[1] = 4;
			EXPECT(report_decode(packet) && reports_bad == 2);
			packet[1] = 6;
			EXPECT(report_decode(packet) && reports_bad == 3);
			packet[1] = 5;
			packet[4 + 6 * 4] = 0;
			EXPECT(report_decode(packet) && reports_bad == 4);
			packet[4 + 6 * 4] = 0x40;
			packet[2 + 6 * 4] = 0xc0;
			EXPECT(report_decode(packet) && reports_bad == 5);
			EXPECT(events == 1 && contact[9].down && peak_contacts == 1);
			EXPECT(!ff_headers && !failed_reads && reports_bad == 5);
			memset(packet + 1, 0xef, 3);
			EXPECT(!report_decode(packet) && !fingers && contacts_up == 1);
		} else if (TEST("terminator")) {
			uint8_t packet[REPORT_LENGTH];
			points(packet, 0, 6);
			packet[1] = 1;
			packet[10] = 0xff;
			EXPECT(report_decode(packet) && events == 1 && last_finger == 0 && !reports_bad);
		} else if (TEST("replace")) {
			uint8_t packet[REPORT_LENGTH];
			points(packet, 4, 4);
			EXPECT(report_decode(packet) && fingers == 4);
			points(packet, 0, 4);
			EXPECT(report_decode(packet) && fingers == 4 && contacts_up == 4 && most_fingers == 4);
			points(packet, 0, MAX_POINTS);
			EXPECT(report_decode(packet) && fingers == MAX_POINTS && !reports_bad);
		} else {
			uint8_t packet[REPORT_LENGTH];
			memset(packet, 0xff, sizeof(packet));
			packet[0] = 0x90; packet[1] = 1;
			packet[2] = 3; packet[3] = 31; packet[4] = 0x24; packet[5] = 255;
			if (TEST("invalid")) packet[1] = 11;
			if (TEST("bounds")) packet[3] = 32;
			EXPECT(report_decode(packet));
			if (TEST("invalid") || TEST("bounds")) {
				EXPECT(!events);
			} else {
				EXPECT(events == 1 && last_type == HAKIOS_TOUCH_DOWN && last_x == 65535 && last_y == 65535);
				EXPECT(report_decode(packet) && events == 1);
				if (TEST("multi")) {
					memcpy(packet + 8, packet + 2, 6);
					packet[10] = 0x34;
					packet[1] = 2;
					EXPECT(report_decode(packet) && events == 2 && last_finger == 3 && peak_contacts == 2);
					release_missing(NULL);
					EXPECT(events == 4 && contacts_up == 2);
				} else if (TEST("lost")) {
					memset(packet, 0xef, 3);
					EXPECT(!report_decode(packet));
					EXPECT(events == 2 && last_type == HAKIOS_TOUCH_UP);
				} else {
					packet[2] = 0x80; packet[3] = 0;
					EXPECT(report_decode(packet) && last_type == HAKIOS_TOUCH_MOVE && last_x == 0);
					packet[2] = 0x40;
					EXPECT(report_decode(packet) && last_type == HAKIOS_TOUCH_UP && events == 3);
				}
			}
		}
	}
	EXPECT(!bad);
	printf("%-20s ok\n", argv[1]);
	return 0;
}
