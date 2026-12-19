/* The USB commands and display check of a diagnostic-only build. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct platform {
	uint64_t fb_base, io_base, io_size, qcom_restart_reason;
};
static struct platform selected = { 0x12340000, 0x4000, 0x1000, 0 };
#define LOADER_RAM_ONLY 1
#define RAM_PLATFORM selected
#define RAM_WIDTH 1200
#define RAM_HEIGHT 1920
#define RAM_STRIDE 4864
#define RAM_SELECTION some_model_panel
static int starts_with(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }
static int str_eq(const char *a, const char *b) { return !strcmp(a, b); }
#include "src/ram_only.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int
main(int argc, char **argv)
{
	const char *allowed[] = { "getvar:selection", "getvar:result", "upload", "oem log", "oem stop", "oem screenshot" };
	const char *idle[] = { "oem run", "oem memmap", "download:00Ab34cd", "reboot-bootloader" };
	const char *never[] = { "oem run 1", "oem hang", "reboot", "oem read boot 0 1000", "oem peek 0 400",
		"oem dsu", "oem ramdisk", "oem ramdisk patch 1000", "oem ufs", "oem selftest", "flash:boot",
		"download:1234567", "download:123456789", "download:0000junk", "upload xyz", "" };
	struct platform other = selected;

	if (argc < 2) {
		puts("commands display restart");
		return 0;
	}
	if (str_eq(argv[1], "commands")) {
		for (int busy = 0; busy <= 1; busy++) {
			for (unsigned i = 0; i < sizeof(allowed) / sizeof(*allowed); i++) {
				CHECK(ram_command(allowed[i], busy));
			}
			for (unsigned i = 0; i < sizeof(idle) / sizeof(*idle); i++) {
				CHECK(ram_command(idle[i], busy) == !busy);
			}
			for (unsigned i = 0; i < sizeof(never) / sizeof(*never); i++) {
				CHECK(!ram_command(never[i], busy));
			}
		}
	} else if (str_eq(argv[1], "restart")) {
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		selected.qcom_restart_reason = 0x4ffc;
		CHECK(ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		other = selected;
		CHECK(!ram_reboot_word(&other, selected.fb_base, 1200, 1920, 4864));
		CHECK(!ram_reboot_word(NULL, selected.fb_base, 1200, 1920, 4864));
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4800));
		selected.qcom_restart_reason = 0x5000;
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		selected.qcom_restart_reason = 0x3ffc;
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		selected.qcom_restart_reason = 0x4001;
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		selected.qcom_restart_reason = 0x4000;
		CHECK(ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
		selected.io_size = 3;
		CHECK(!ram_reboot_word(&selected, selected.fb_base, 1200, 1920, 4864));
	} else if (str_eq(argv[1], "display")) {
		CHECK(str_eq(RAM_NAME(RAM_SELECTION), "some_model_panel"));
		CHECK(ram_display_matches(&selected, selected.fb_base, 1200, 1920, 4864));
		CHECK(!ram_display_matches(&other, selected.fb_base, 1200, 1920, 4864));
		CHECK(!ram_display_matches(NULL, 0, 1200, 1920, 4864));
		CHECK(!ram_display_matches(&selected, 0, 1200, 1920, 4864));
		CHECK(!ram_display_matches(&selected, selected.fb_base, 1200, 1920, 4800));
		CHECK(!ram_display_matches(&selected, selected.fb_base, 1200, 1930, 4864));
		CHECK(!ram_display_matches(&selected, selected.fb_base, 1210, 1920, 4864));
	} else {
		return 2;
	}
	fprintf(stderr, "%-12s ok\n", argv[1]);
	return 0;
}
