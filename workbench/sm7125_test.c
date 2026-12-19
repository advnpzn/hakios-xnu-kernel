/* Independent of a device package and vendor files. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "board/sm7125_glink.h"
#include "board/sm7125_fix.h"

struct platform { uint64_t fb_base, io_base, io_size, qcom_restart_reason; };
static struct platform selected = { 0x12340000, 0x4000, 0x1000, 0x4100 };
#define LOADER_RAM_ONLY 1
#define RAM_RADIO_STAGE 3
#define RAM_RADIO_SECONDS 300
#define RAM_PLATFORM selected
#define RAM_WIDTH 1200
#define RAM_HEIGHT 1920
#define RAM_STRIDE 4864
static int starts_with(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }
static int str_eq(const char *a, const char *b) { return !strcmp(a, b); }
#include "src/ram_only.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static int
fragments(void)
{
	uint8_t first[4096], tail[120], *p = first;
	uint32_t n = sizeof(first);
	memset(first, 0x1c, sizeof(first));
	memset(tail, 0xa7, sizeof(tail));
	CHECK(sm7125_fragment(9, 5, false, &p, &n, 120) == 0);
	p = tail;
	n = sizeof(tail);
	CHECK(sm7125_fragment(9, 6, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(8, 5, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(9, 5, true, &p, &n, 0) == 1);
	CHECK(n == 4216 && !memcmp(p, first, 4096) && !memcmp(p + 4096, tail, 120));
	p = first;
	n = sizeof(first);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, UINT32_MAX) < 0);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, 120) == 0);
	n = 119;
	CHECK(sm7125_fragment(1, 2, true, &p, &n, 0) < 0);
	n = 120;
	CHECK(sm7125_fragment(1, 2, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, 0) == 1);
	return 0;
}

static int
loader(void)
{
	uint8_t root[4096] = { 0 };
	const char args[] = "rd=md0 ufs=0 sm7125_radio=3 loader_return_after=300";
	CHECK(ram_reboot_word(&selected, selected.fb_base, RAM_WIDTH, RAM_HEIGHT, RAM_STRIDE));
	CHECK(ram_command("oem ramdisk", 0) && ram_command("oem ramdisk none", 0));
	CHECK(!ram_command("oem ramdisk", 1) && !ram_command("oem ramdisk none", 1));
	CHECK(!ram_command("oem ramdisk append", 0) && !ram_command("oem ramdisk patch 0", 0));
	CHECK(!ram_command("oem read boot 0 10", 0) && !ram_command("flash:boot", 0));
	CHECK(ram_radio_args(args));
	CHECK(!ram_radio_args("rd=md0 ufs=0 sm7125_radio=8 loader_return_after=300"));
	CHECK(!ram_radio_args("rd=md0 ufs=0 sm7125_radio=3 loader_return_after=3000"));
	CHECK(!ram_radio_args("rd=md0 ufs=0 sm7125_radio=3 loader_return_after=300 lowdma=1"));
	CHECK(!ram_radio_args("rd=md0 ufs=0 ufs=0 sm7125_radio=3 loader_return_after=300"));
	CHECK(!ram_radio_image(root, sizeof(root)));
	memcpy(root + 32, "NXSB", 4);
	root[37] = 16;
	root[40] = 1;
	CHECK(ram_radio_image(root, sizeof(root)));
	CHECK(!ram_radio_image(root, sizeof(root) - 1));
	CHECK(!ram_radio_image(root, RAM_RADIO_LIMIT + 4096));
	root[40] = 2;
	CHECK(!ram_radio_image(root, sizeof(root)));
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc == 1) {
		puts("fragments loader location");
		return 0;
	}
	if (str_eq(argv[1], "fragments")) return fragments();
	if (str_eq(argv[1], "loader")) return loader();
	if (!str_eq(argv[1], "location")) return 2;
	CHECK(sm7125_satellite_fix(true, 1, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(false, 1, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 0, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 4, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 0x11, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 0x21, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 4, 0x7ff8000000000000ULL, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 4, 0, 0xc066800000000001ULL));
	return 0;
}
