/* Restricted loader arguments and layout checks against simulated 4 KiB blocks. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "src/ufs_crc32.h"

struct platform {
	uint64_t fb_base, io_base, io_size, qcom_restart_reason;
};
static struct platform selected = { 0x8000, 0x1000, 0x1000, 0x1000 };
#define LOADER_RAM_ONLY 1
#define RAM_PLATFORM selected
#define RAM_WIDTH 800
#define RAM_HEIGHT 600
#define RAM_STRIDE 3200
#define RAM_STORAGE_PARTITION userdata
#define RAM_STORAGE_DATA 3145728
#define RAM_EXTRA_START 0xa1800000ULL
static int starts_with(const char *a, const char *b) { return !strncmp(a, b, strlen(b)); }
static int str_eq(const char *a, const char *b) { return !strcmp(a, b); }
#include "src/ram_only.h"

#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)
#define BLOCK_DARWIN_FIRST 500
#define BLOCK_WRITE_FIRST RAM_STORAGE_DATA
#define EFI_ERROR(s) ((s) != 0)
typedef struct {
	uint32_t media_id;
} media;
typedef struct efi_block_io {
	media *media;
	int (*read_blocks)(struct efi_block_io *, uint32_t, uint64_t, uint64_t, void *);
} efi_block_io;
static uint8_t block_buffer[4096], system_block[4096], layout_block[4096], data_block[4096];
#include "src/storage_layout.h"

/* Exercise the real upload loop with small transfers. Each poll consumes
 * the UFS scratch buffer and must follow exactly one completed transfer. */
#define USB_CHUNK 16u
static uint64_t host_last_cmd;
static int block_enabled;
static unsigned transfers, polls, failed_at, copied;
static uint8_t uploaded[64];
#define READ_SYSREG(reg) transfers

static int64_t
usb_tx(const uint8_t *data, uint64_t n)
{
	if (++transfers == failed_at) return -1;
	if (n > USB_CHUNK || n > sizeof(uploaded) - copied) return -1;
	memcpy(uploaded + copied, data, n);
	copied += (unsigned)n;
	return (int64_t)n;
}

static void
block_poll(void)
{
	if (++polls != transfers || host_last_cmd != transfers) polls = 100;
	memset(block_buffer, 0, sizeof(block_buffer));
}

#include "src/upload.h"
#undef READ_SYSREG
#undef USB_CHUNK

static int
upload_test(void)
{
	uint8_t source[49];
	for (unsigned i = 0; i < sizeof(source); i++) source[i] = (uint8_t)(i + 1);
	for (unsigned n = 0; n <= sizeof(source); n++) {
		for (unsigned mode = 0; mode < 4; mode++) {
			int live = mode != 1;
			block_enabled = mode != 2;
			memcpy(block_buffer, source, n);
			const uint8_t *data = mode == 3 ? block_buffer : source;
			transfers = polls = copied = 0;
			host_last_cmd = 0;
			EXPECT(fb_upload_chunks(data, n, live));
			EXPECT(copied == n && !memcmp(uploaded, source, n));
			EXPECT(host_last_cmd == transfers && transfers == (n + 15) / 16);
			EXPECT(polls == (mode == 0 && transfers ? transfers - 1 : 0));
		}
	}
	for (failed_at = 1; failed_at <= 4; failed_at++) {
		transfers = polls = copied = 0;
		host_last_cmd = 0;
		EXPECT(!fb_upload_chunks(source, sizeof(source), 1));
		EXPECT(transfers == failed_at && polls == failed_at - 1 && host_last_cmd == polls);
		EXPECT(copied == polls * 16 && !memcmp(uploaded, source, copied));
	}
	return 0;
}

static int
read_block(efi_block_io *bio, uint32_t id, uint64_t block, uint64_t size, void *out)
{
	if (id != bio->media->media_id || size != 4096) return 1;
	if (block == 0) memcpy(out, system_block, 4096);
	else if (block == BLOCK_WRITE_FIRST - 1) memcpy(out, layout_block, 4096);
	else if (block == BLOCK_WRITE_FIRST) memcpy(out, data_block, 4096);
	else return 1;
	return 0;
}

static void
make_nx(uint8_t *p, uint64_t count, uint8_t id)
{
	uint64_t a = 0, b = 0;
	uint32_t words[2];
	memcpy(p + 32, "NXSB\0\x10\0\0", 8);
	memcpy(p + 40, &count, 8);
	memset(p + 72, id, 16);
	for (unsigned k = 8; k < 4096; k += 4) {
		uint32_t n;
		memcpy(&n, p + k, 4);
		a = (a + n) % UINT32_MAX;
		b = (b + a) % UINT32_MAX;
	}
	words[0] = (uint32_t)(UINT32_MAX - (a + b) % UINT32_MAX);
	words[1] = (uint32_t)(UINT32_MAX - (a + words[0]) % UINT32_MAX);
	memcpy(p, words, sizeof(words));
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("arguments layout crc32 upload");
		return 0;
	}
	if (str_eq(argv[1], "upload")) return upload_test();
	if (str_eq(argv[1], "cmdline") && argc == 3) {
		return ram_storage_args(argv[2]) ? 0 : 1;
	}
	if (str_eq(argv[1], "crc32")) {
		uint8_t sample[4096 + 8];
		for (unsigned i = 0; i < sizeof(sample); ++i) sample[i] = (uint8_t)(i * 17u + (i >> 3));
		for (int hw = 0; hw <= 1; hw++) {
			EXPECT(ufs_crc32_bytes((const uint8_t *)"123456789", 9, hw) == 0xcbf43926u);
			EXPECT(ufs_crc32_bytes(NULL, 0, hw) == 0);
		}
		for (unsigned skip = 0; skip < 8; ++skip) {
			const uint8_t *p = sample + skip;
			for (unsigned n = 0; n <= 32; ++n) {
				EXPECT(ufs_crc32_bytes(p, n, 1) == ufs_crc32_bytes(p, n, 0));
				EXPECT(ufs_crc32_bytes(p, 4096 - n, 1) == ufs_crc32_bytes(p, 4096 - n, 0));
			}
		}
	} else if (str_eq(argv[1], "arguments")) {
#define DISK "rd=md0 ufs=2 ufs_write=1 root_apfs=ufs_darwin var_apfs=1"
#ifdef RAM_STORAGE_METAL
#define SERVICES " battery=2 thermal=1 loader_return_after=360 hakios_watchdog=120 hakios_driverkit=1 systrace=0" \
	" metal_all=1 metal_strict=1"
#define DEVICES " adsp=0 wifi=0 sound=0"
#define GOOD DISK " gpu=1 metal=1" SERVICES DEVICES
#else
#define GOOD DISK " gpu=0 adsp=0 wifi=0 sound=0"
#endif
		const char *bad[] = { "", "rd=md0 ufs=2", GOOD " ufs_write=1", GOOD " ufs_write=0", GOOD " ufs=1",
#ifdef RAM_STORAGE_METAL
			DISK " gpu=1" SERVICES DEVICES, DISK " gpu=0 metal=1" SERVICES DEVICES,
			DISK " gpu=1 metal=0" SERVICES DEVICES, DISK " gpu=1 metal=1" DEVICES,
			GOOD " gpu=1", GOOD " metal=1", GOOD " thermal=0", GOOD " battery=1",
			GOOD " metal_all=1", GOOD " metal_strict=0", GOOD " metal_not=SpringBoard",
			GOOD " metal_luma_boost=0", GOOD " metal_fps=draws", GOOD " metal_luma_boost=1 metal_luma_boost=1",
			GOOD " metal_fps=draws,mainpass metal_fps=draws,mainpass",
			GOOD " a618_dvfs=0", GOOD " a618_dvfs=2", GOOD " a618_dvfs=1 a618_dvfs=1",
			GOOD " a618_dvfs=1 a618_clock=1", GOOD " metal_fps=draws,mainpass a618_clock=1",
			GOOD " a618_dvfs=1 metal_fps=draws,mainpass a618_clock=2",
			GOOD " a618_dvfs=1 metal_fps=draws,mainpass a618_clock=1 a618_clock=1",
			GOOD " ufs_bench=1", GOOD " ufs_bench=2 ufs_bench=2", GOOD " ufs_bench=2x",
			GOOD " systrace=1", GOOD " hakios_watchdog=0", GOOD " loader_return_after=500",
#else
			GOOD " metal=1", GOOD " metal=0 metal=0", GOOD " metal_luma_boost=1", GOOD " metal_fps=draws,mainpass",
			GOOD " a618_dvfs=1", GOOD " a618_clock=1",
			GOOD " ufs_bench=2",
#endif
			GOOD " arcturus=1", GOOD " arcturus_log=1", GOOD " metal_probe=1", GOOD " gpu_recover=1",
			GOOD " gpu", GOOD " adreno_keep=1", GOOD " adreno_dirty=1", GOOD " a618_other=1",
			DISK, DISK " gpu=0 adsp=0 sound=0", GOOD " wifi=1", GOOD " gpu=0", GOOD " adsp=1",
			GOOD " lowdma=0xb4000000", GOOD " lowdma_mb=128", GOOD " sm7125_radio=1", GOOD " a618_draw=1",
			GOOD " var_apfs=format", GOOD " var_store=1", GOOD " rd=md1", GOOD " root_apfs=ufs_other",
			GOOD " ufs_native=1", GOOD " ufs_shared_pa=1", GOOD " ufs_probe=1", GOOD "\tother",
			"rd=md0 ufs=2 ufs_write=1 root_apfs=ufs_darwin var_apfs=format" };
		EXPECT(ram_reboot_word(&selected, selected.fb_base, 800, 600, 3200));
		EXPECT(ram_storage_args(GOOD));
#ifdef RAM_STORAGE_METAL
		EXPECT(ram_storage_args(GOOD " a618_dvfs=1"));
		EXPECT(ram_storage_args(GOOD " a618_dvfs=1 a618_clock=1 metal_fps=draws,mainpass"));
		EXPECT(ram_storage_args(GOOD " a618_dvfs=1 ufs_bench=2"));
#endif
		EXPECT(ram_storage_args("-v  " GOOD "  cpus=7 "));
		for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) EXPECT(!ram_storage_args(bad[i]));
		EXPECT(!ram_command("flash:userdata", 0) && !ram_command("oem ufs", 0));
		EXPECT(!ram_command("oem run", 1) && ram_command("oem run", 0));
	} else if (str_eq(argv[1], "layout")) {
		media unit = { 42 };
		efi_block_io bio = { &unit, read_block };
		uint64_t record[] = { BLOCK_DARWIN_FIRST, BLOCK_WRITE_FIRST, 1024, 4000000 };
		uint64_t blocks = BLOCK_WRITE_FIRST + record[3];
		make_nx(system_block, record[2], 1);
		make_nx(data_block, record[3], 2);
		EXPECT(!block_storage_layout(&bio, blocks));
		memcpy(layout_block, "HKSPLIT1", 8);
		memcpy(layout_block + 8, record, sizeof(record));
		memset(layout_block + 40, 1, 16);
		memset(layout_block + 56, 2, 16);
		EXPECT(block_storage_layout(&bio, blocks));
		EXPECT(!block_storage_layout(&bio, blocks - 1));
		for (unsigned i = 0; i < 72; ++i) {
			layout_block[i] ^= 1;
			EXPECT(!block_storage_layout(&bio, blocks));
			layout_block[i] ^= 1;
		}
		data_block[4000] ^= 1;
		EXPECT(!block_storage_layout(&bio, blocks));
		data_block[4000] ^= 1;
		make_nx(system_block, blocks, 1);
		EXPECT(!block_storage_layout(&bio, blocks));
	} else return 1;
	return 0;
}
