/* Model the PM6150L and its board-selected routes. One process per scenario. */
#include <unistd.h>
#include "fakekernel.h"
#define SPMI_CHANNELS 512
#include "spmi_model.h"

static uint32_t rd(vm_offset_t a) { return spmi_model_rd(a); }
static void wr(vm_offset_t a, uint32_t v) { spmi_model_wr(a, v); }
vm_offset_t ml_io_map(vm_offset_t a, vm_size_t n __unused) { return a; }
static int held, locks;
void hakios_spmi_lock(void) { held++; locks++; }
void hakios_spmi_unlock(void) { held--; }
#pragma GCC diagnostic ignored "-Wformat"
#define KERNEL 1
#include "board/board.c"
#define say(...) ((void)0)
#include "board/pm6150l_wled.h"
#undef say

static struct spmi_peripheral ctrl = { .id = 0x5d8 }, sink = { .id = 0x5d9 };
static int bad, latched, latches;
static bool corrupt, exiting;
static void
write_sink(struct spmi_peripheral *p, uint8_t r, uint8_t v)
{
	if (held != !exiting || (r != 0x53 && r != 0x54 && r != 0x65) ||
	    (r == 0x65 && v > 1) || (r == 0x54 && v > 15)) {
		bad++;
	}
	if (r == 0x65 && v == 1 && p->reg[r] == 0) {
		latched = p->reg[0x53] + 256 * p->reg[0x54];
		latches++;
	}
	p->reg[r] = corrupt && r == 0x54 ? v ^ 1 : v;
}

#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL %s line %d %s\n", argv[1], __LINE__, #c); return 1; } } while (0)
#define TEST(s) !strcmp(argv[1], s)
int
main(int argc, char **argv)
{
	if (argc != 2) {
		puts("probe owner subtype strings width source second wrong_channel pending dark changes lost readback unsafe"
		    " alternate missing wrong_sink wrong_control invalid_channel invalid_strings");
		return 0;
	}
	board = "phone-video";
	const struct hakios_board *b = hakios_board();
	struct hakios_wled5 cfg = { .control = 0x5d8, .sink = 0x5d9, .channel = 213, .strings = 0x70 };
	if (TEST("alternate")) {
		cfg.channel = 129;
		cfg.strings = 0x30;
		ctrl.id = cfg.control = 0x3d8;
		sink.id = cfg.sink = 0x3d9;
	}
	spmi.core = b->spmi.core;
	spmi.cnfg = b->spmi.cnfg;
	spmi.channels = b->spmi.channels;
	spmi.observer = b->spmi.observer;
	spmi_channel(212, &ctrl, 0);
	spmi_channel(TEST("wrong_channel") ? 214 : cfg.channel, &sink, TEST("owner"));
	ctrl.reg[4] = sink.reg[4] = 0x17;
	ctrl.reg[5] = 0x12;
	sink.reg[5] = TEST("subtype") ? 0x12 : 0x13;
	sink.reg[0x46] = TEST("strings") ? 0x80 : cfg.strings;
	sink.reg[0x50] = 0x80;
	sink.reg[0x51] = TEST("source");
	sink.reg[0x52] = TEST("width");
	sink.reg[0x53] = TEST("dark") ? 0 : 0xa6;
	sink.reg[0x54] = TEST("dark") ? 0 : 6;
	sink.reg[0x60] = TEST("second") ? 0x80 : 0;
	sink.reg[0x65] = TEST("pending") ? 1 : 3;
	sink.written = write_sink;
	if (TEST("wrong_sink")) cfg.sink++;
	if (TEST("wrong_control")) cfg.control--;
	if (TEST("invalid_channel")) cfg.channel = 512;
	if (TEST("invalid_strings")) cfg.strings = 1;
	bool ok = wled_start(TEST("missing") ? NULL : &cfg, !TEST("probe"));
	EXPECT(!spmi.writes && !held && !spmi.denied && !spmi.elsewhere);
	if (TEST("changes") || TEST("alternate")) {
		EXPECT(ok && wled.original == 1702);
		EXPECT(wled_level(0) == 48 && wled_level(1001) == 4095);
		EXPECT(wled_level(600) == 1504);
		EXPECT(!wled_set(4096, false) && !spmi.writes);
		EXPECT(wled_set(516, false) && latched == 516);
		EXPECT(wled_set(2139, false) && latched == 2139);
		EXPECT(wled_set(0, false) && latched == 0);
		int prior = locks;
		exiting = true;
		EXPECT(wled_set(wled.original, true) && latched == 1702 && locks == prior);
		EXPECT(latches == 4 && sink.writes == 20 && !sink.reg[0x65]);
	} else if (TEST("lost") || TEST("readback") || TEST("unsafe")) {
		EXPECT(ok);
		spmi.drop_writes = TEST("lost");
		corrupt = TEST("readback");
		if (TEST("unsafe")) {
			sink.reg[0x65] = 2;
		}
		EXPECT(!wled_set(900, false) && !wled.active);
		unsigned count = sink.writes;
		EXPECT(!wled_set(900, false) && count == sink.writes && !latches);
	} else {
		EXPECT(!ok && !wled_set(350, false) && !spmi.writes);
	}
	EXPECT(!held && !ctrl.writes && !bad && !spmi.denied && !spmi.elsewhere && !spmi.past_the_table);
	printf("%s ok\n", argv[1]);
	return 0;
}
