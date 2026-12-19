/* Independent of a device package and vendor files. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "board/sm7125_glink.h"
#include "fakekernel.h"
#include "board/loc.c"

/* The radio service thread calls the actual LOC client. No transport, file or device is opened here. */
static uint32_t sm7125_radio;
static bool sm7125_en0_up, g_modem_crashed, have_loc;
static int sm7125_engine, sm7125_solution, sm7125_tracking, sm7125_heard, sm7125_gps;
#define HAKIOS_HAS_GNSS_QMI_LOC 1
#define hakios_board_has(feature) ((feature) == HAKIOS_HAS_GNSS_QMI_LOC && have_loc)
#define hakios_say printf
static int
tftp_file(const char *path, uint64_t offset, void *buffer, int length, uint64_t *size)
{
	return ENOENT;
}

static uint8_t sent[4];
static unsigned sends;
static bool
tftp_send_to(uint32_t node, uint32_t port, uint32_t source, const uint8_t *data, size_t n)
{
	if (n < 7 || sends >= sizeof(sent)) return false;
	sent[sends++] = data[3];
	return true;
}
#include "board/sm7125_gnss.h"

struct platform { uint64_t fb_base, io_base, io_size, qcom_restart_reason; };
static struct platform selected = { 0x12340000, 0x4000, 0x1000, 0x4100 };
#define LOADER_RAM_ONLY 1
#ifndef RAM_RADIO_STAGE
#define RAM_RADIO_STAGE 3
#endif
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
combined(void)
{
	const uint8_t sky[] = {4, 0, 0, LOC_SV_INFO, 0, 4, 0, 0x10, 1, 0, 0};
	boot_args = "loader_return_after=300";
	for (unsigned i = 0; i <= 10; i++) CHECK(sm7125_loc_stage(i) == (i == 3 || i == 9));
	sm7125_radio = 9;
	qmi_loc_init();
	CHECK(!qmi_loc.ready);   /* no GNSS feature */
	have_loc = true;
	sm7125_radio = 8;
	qmi_loc_init();
	CHECK(!qmi_loc.ready);   /* ordinary Wi-Fi */
	sm7125_radio = 9;
	qmi_loc_init();
	CHECK(qmi_loc.ready && !qmi_loc.client.connected && !sm7125_engine);
	qmi_loc.server(qmi_loc.context, true, QMI_LOC_SERVICE, 1, 0, 1, 2);
	for (int i = 0; i < 3; i++) qmi_loc_pump();
	CHECK(qmi_loc.client.running && sends == 3 && sent[0] == LOC_REGISTER_EVENTS &&
	    sent[1] == LOC_SET_OPERATION_MODE && sent[2] == LOC_START);
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	CHECK(qmi_loc.client.state.sky_reports == 1 && !qmi_loc.sky_while_up);
	sm7125_en0_up = true;
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	qmi_loc_changed(NULL, &qmi_loc.client.state);  /* same count twice */
	sm7125_en0_up = false;
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	CHECK(qmi_loc.client.state.sky_reports == 3 && qmi_loc.sky_while_up == 1 && !sm7125_solution);
	qmi_loc.stop = mach_absolute_time();
	qmi_loc_pump();
	qmi_loc_pump();
	CHECK(qmi_loc.closed && !qmi_loc.client.running && sends == 4 && sent[3] == LOC_STOP);
	return 0;
}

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
#define RADIO_ARGS "rd=md0 ufs=0 sm7125_radio=" RAM_NAME(RAM_RADIO_STAGE) " loader_return_after=300"
	CHECK(ram_reboot_word(&selected, selected.fb_base, RAM_WIDTH, RAM_HEIGHT, RAM_STRIDE));
	CHECK(ram_command("oem ramdisk", 0) && ram_command("oem ramdisk none", 0));
	CHECK(!ram_command("oem ramdisk", 1) && !ram_command("oem ramdisk none", 1));
	CHECK(!ram_command("oem ramdisk append", 0) && !ram_command("oem ramdisk patch 0", 0));
	CHECK(!ram_command("oem read boot 0 10", 0) && !ram_command("flash:boot", 0));
	CHECK(ram_radio_args(RADIO_ARGS));
	CHECK(!ram_radio_args("rd=md0 ufs=0 sm7125_radio=8 loader_return_after=300"));
	CHECK(ram_radio_args("rd=md0 ufs=0 sm7125_radio=9 loader_return_after=300") == (RAM_RADIO_STAGE == 9));
	CHECK(ram_radio_args("rd=md0 ufs=0 sm7125_radio=3 loader_return_after=300") == (RAM_RADIO_STAGE == 3));
	CHECK(!ram_radio_args(RADIO_ARGS "0"));
	CHECK(!ram_radio_args(RADIO_ARGS " lowdma=1"));
	CHECK(!ram_radio_args(RADIO_ARGS " ufs=0"));
	CHECK(!ram_radio_args(RADIO_ARGS " ufs=2"));
#undef RADIO_ARGS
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
		puts("fragments loader location combined");
		return 0;
	}
	if (str_eq(argv[1], "combined")) return combined();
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
