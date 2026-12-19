/* The RAM loader can request a reboot to the bootloader through the system PON. */
#include <string.h>
#include "spmi_model.h"

static unsigned waits;
static uint32_t pon_rd(uint64_t a) { return spmi_model_rd(a); }
static void pon_wr(uint64_t a, uint32_t v) { spmi_model_wr(a, v); }
static void pon_wait_us(void) { waits++; }
#define LOADER_RAM_ONLY
#include "src/ram_pon.h"

static struct spmi_peripheral pon = { .id = 8 };
static int corrupt, unexpected;
static void
observe(struct spmi_peripheral *p, uint8_t reg, uint8_t value)
{
	if (reg != PON_RB_SPARE || (value & ~1) != 4) {
		unexpected++;
	}
	p->reg[reg] = corrupt ? 0 : value;
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s line %d: %s\n", argv[1], __LINE__, #c); return 1; } } while (0)
#define TEST(s) (!strcmp(argv[1], s))
int
main(int argc, char **argv)
{
	struct ram_pon p = { .core = 0x400000, .cnfg = 0x500000, .channels = 0x600000,
	    .observer = 0x1000000, .ee = 1, .channel = 9, .peripheral = 8 };
	if (argc < 2) {
		puts("normal bit0 repeated disabled other_arbiter short_table empty_table wrong_owner different_pon "
		    "wrong_type secondary deaf drop_read drop_write corrupt");
		return 0;
	}

	spmi.core = p.core;
	spmi.cnfg = p.cnfg;
	spmi.observer = p.observer + 0x10000 * p.ee;
	spmi.channels = p.channels;
	spmi.ee = p.ee;
	spmi_channel(p.channel, &pon, p.ee);
	pon.reg[4] = 1;
	pon.reg[5] = 4;
	pon.reg[PON_RB_SPARE] = TEST("bit0") ? 0xa1 : TEST("repeated") ? 4 : 0xa0;
	pon.written = observe;
	if (TEST("disabled")) p.core = 0;
	if (TEST("other_arbiter")) spmi.version = 0x70000000;
	if (TEST("short_table")) spmi.says_channels = p.channel + 1;
	if (TEST("empty_table")) spmi.says_channels = 1;
	if (TEST("wrong_owner")) spmi.owner[p.channel]++;
	if (TEST("different_pon")) p.peripheral++;
	if (TEST("wrong_type")) pon.reg[4] = 2;
	if (TEST("secondary")) pon.reg[5] = 5;
	if (TEST("deaf")) spmi.deaf = true;
	if (TEST("drop_read")) spmi.drop_reads = 1;
	if (TEST("drop_write")) spmi.drop_writes = 1;
	if (TEST("corrupt")) corrupt = 1;

	int ok = ram_pon_bootloader(&p);
	CHECK(!unexpected && !spmi.elsewhere && !spmi.past_the_table && !spmi.denied);
	if (TEST("normal") || TEST("bit0") || TEST("repeated")) {
		CHECK(ok && pon.writes == (TEST("repeated") ? 0 : 1));
		CHECK(pon.reg[PON_RB_SPARE] == (TEST("bit0") ? 5 : 4));
	} else {
		CHECK(!ok && pon.writes == (unsigned)corrupt);
	}
	CHECK(waits == (TEST("deaf") ? ARB_TRANSFER_TIMEOUT_US : 0));
	fprintf(stderr, "%-18s ok\n", argv[1]);
	return 0;
}
