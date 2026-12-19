/* Part of the loader (included by loader.c, not compiled alone): USB diagnostics with an optional bounded UFS service. */
#if defined(RAM_STORAGE_DATA) && (!defined(LOADER_RAM_ONLY) || !defined(RAM_STORAGE_PARTITION))
#error The data window requires the restricted single-partition loader.
#endif
#if defined(RAM_STORAGE_METAL) && (!defined(RAM_STORAGE_DATA) || !defined(RAM_EXTRA_START))
#error Metal requires the bounded UFS loader with the VM bank checks.
#endif
#if defined(RAM_STORAGE_FIRST_BOOT) && !defined(RAM_STORAGE_METAL)
#error The first-boot window requires the supervised Metal loader.
#endif
#if defined(RAM_STORAGE_MANUAL) && (!defined(RAM_STORAGE_METAL) || defined(RAM_STORAGE_FIRST_BOOT))
#error Manual return requires its own supervised Metal loader.
#endif
/*
 * Only for bring-up. The board and geometry come from the selected package.
 * A common framebuffer cannot distinguish devices with the same UEFI layout.
 * Check the retail SKU and panel on the host before booting this loader.
 */
#ifdef LOADER_RAM_ONLY
#define RAM_NAME_(v) #v
#define RAM_NAME(v) RAM_NAME_(v)

static int
ram_display_matches(const struct platform *platform, uint64_t base, uint32_t w, uint32_t h, uint32_t stride)
{
	return platform == &RAM_PLATFORM && base && base == RAM_PLATFORM.fb_base &&
	       w == RAM_WIDTH && h == RAM_HEIGHT && stride == RAM_STRIDE;
}

static int
ram_reboot_word(const struct platform *platform, uint64_t base, uint32_t w, uint32_t h, uint32_t stride)
{
	if (!ram_display_matches(platform, base, w, h, stride)) {
		return 0;
	}
	uint64_t addr = platform->qcom_restart_reason;
	return addr && !(addr & 3) && addr >= platform->io_base && platform->io_size >= 4 &&
	       addr - platform->io_base <= platform->io_size - 4;
}

#ifdef RAM_STORAGE_PARTITION
#ifdef RAM_RADIO_STAGE
#error A private radio root cannot use a storage loader.
#endif
#ifdef RAM_STORAGE_DATA
#define RAM_STORAGE_ACCESS "system read only, data writable"
#define RAM_STORAGE_WRITES 1
#else
#define RAM_STORAGE_ACCESS "read only"
#define RAM_STORAGE_WRITES 0
#endif

/* Keep the access mode a build choice. Reject duplicates, direct controller
 * access, alternate roots and requests to format an existing volume. */
static int
ram_storage_args(const char *line)
{
	unsigned ufs = 0, root = 0, writes = 0, system = 0, data = 0;
#ifdef RAM_EXTRA_START
	unsigned gpu = 0, metal = 0, adsp = 0, sound = 0, wifi = 0;
#ifdef RAM_STORAGE_METAL
	unsigned gauge = 0, thermal = 0, seconds = 0, watchdog = 0, driverkit = 0, trace = 0, clients = 0, strict = 0;
	unsigned luma = 0, timing = 0, dvfs = 0, bench = 0, clock_check = 0;
#ifdef RAM_STORAGE_MANUAL
	unsigned cooling = 0, failures = 0, named = 0, live = 0, watchdog_trace = 0, observe = 0;
#endif
#endif
#endif
	if (!line) return 0;
	while (*line) {
		while (*line == ' ') line++;
		const char *end = line;
		while (*end && *end != ' ') {
			if ((unsigned char)*end < 0x21 || (unsigned char)*end > 0x7e) return 0;
			end++;
		}
#define TOKEN_IS(s) (starts_with(line, s) && (unsigned)(end - line) == sizeof(s) - 1)
		if (starts_with(line, "ufs=")) {
			if (!TOKEN_IS("ufs=2") || ufs++) return 0;
		} else if (starts_with(line, "rd=")) {
			if (!TOKEN_IS("rd=md0") || root++) return 0;
#ifdef RAM_EXTRA_START
		/* These profiles can use the entire low DMA pool for VM pages. */
		} else if (starts_with(line, "gpu=")) {
#ifdef RAM_STORAGE_METAL
			if (!TOKEN_IS("gpu=1") || gpu++) return 0;
		} else if (starts_with(line, "metal=")) {
			if (!TOKEN_IS("metal=1") || metal++) return 0;
		} else if (TOKEN_IS("metal_all=1")) {
			if (clients++) return 0;
		} else if (TOKEN_IS("metal_strict=1")) {
			if (strict++) return 0;
		} else if (TOKEN_IS("metal_luma_boost=1")) {
			if (luma++) return 0;
		} else if (TOKEN_IS("a618_dvfs=1")) {
			if (dvfs++) return 0;
		} else if (TOKEN_IS("a618_clock=1")) {
			if (clock_check++) return 0;
		} else if (TOKEN_IS("ufs_bench=2")) {
			if (bench++) return 0;
		} else if (TOKEN_IS("metal_fps=draws,mainpass")) {
			if (timing++) return 0;
		} else if (starts_with(line, "battery=")) {
			if (!TOKEN_IS("battery=2") || gauge++) return 0;
		} else if (starts_with(line, "thermal=")) {
			if (!TOKEN_IS("thermal=1") || thermal++) return 0;
#ifdef RAM_STORAGE_MANUAL
		} else if (starts_with(line, "th_board=")) {
			if (!TOKEN_IS("th_board=1") || cooling++) return 0;
#endif
		} else if (starts_with(line, "loader_return_after=")) {
#ifdef RAM_STORAGE_MANUAL
			if (!TOKEN_IS("loader_return_after=0") || seconds++) return 0;
#elif defined(RAM_STORAGE_FIRST_BOOT)
			if (!TOKEN_IS("loader_return_after=900") || seconds++) return 0;
#else
			if (!TOKEN_IS("loader_return_after=360") || seconds++) return 0;
#endif
		} else if (starts_with(line, "hakios_watchdog=")) {
			if (!TOKEN_IS("hakios_watchdog=120") || watchdog++) return 0;
		} else if (starts_with(line, "hakios_driverkit=")) {
			if (!TOKEN_IS("hakios_driverkit=1") || driverkit++) return 0;
		} else if (starts_with(line, "systrace=")) {
#ifdef RAM_STORAGE_MANUAL
			if (trace++ || (!TOKEN_IS("systrace=0") && !TOKEN_IS("systrace=1"))) return 0;
			failures = TOKEN_IS("systrace=1");
		} else if (starts_with(line, "hakios_watchdog_trace=")) {
			if (!TOKEN_IS("hakios_watchdog_trace=1") || watchdog_trace++) return 0;
		} else if (starts_with(line, "hakios_watchdog_observe")) {
			if (!TOKEN_IS("hakios_watchdog_observe=1") || observe++) return 0;
		} else if (TOKEN_IS("systrace_live=1")) {
			if (live++) return 0;
		} else if (starts_with(line, "systrace")) {
			if (named++ || (!TOKEN_IS("systrace_name=SpringBoard") && !TOKEN_IS("systrace_name=backboardd") &&
			    !TOKEN_IS("systrace_name=chronod"))) return 0;
#else
			if (!TOKEN_IS("systrace=0") || trace++) return 0;
		} else if (starts_with(line, "hakios_watchdog_observe")) {
			return 0;
		} else if (starts_with(line, "systrace")) {
			return 0;
#endif
#else
			if (!TOKEN_IS("gpu=0") || gpu++) return 0;
		} else if (starts_with(line, "metal=")) {
			if (!TOKEN_IS("metal=0") || metal++) return 0;
#endif
		} else if (starts_with(line, "adsp=")) {
			if (!TOKEN_IS("adsp=0") || adsp++) return 0;
		} else if (starts_with(line, "sound=")) {
			if (!TOKEN_IS("sound=0") || sound++) return 0;
		} else if (starts_with(line, "wifi=")) {
			if (!TOKEN_IS("wifi=0") || wifi++) return 0;
		} else if (starts_with(line, "lowdma") || starts_with(line, "adreno") || starts_with(line, "arcturus") ||
		    starts_with(line, "gpu") || starts_with(line, "metal") || starts_with(line, "sm7125_radio") ||
		    starts_with(line, "a618_")) {
			return 0;
#endif
#ifdef RAM_STORAGE_DATA
		} else if (TOKEN_IS("ufs_write=1")) {
			if (writes++) return 0;
		} else if (TOKEN_IS("root_apfs=ufs_darwin")) {
			if (system++) return 0;
		} else if (TOKEN_IS("var_apfs=1")) {
			if (data++) return 0;
#endif
		} else if (starts_with(line, "ufs_") || starts_with(line, "root_apfs=") ||
		    starts_with(line, "var_apfs=") || starts_with(line, "var_store=")) {
			return 0;
		}
#undef TOKEN_IS
		line = end;
	}
#ifdef RAM_EXTRA_START
	if (!gpu || !adsp || !sound || !wifi) return 0;
#ifdef RAM_STORAGE_METAL
	if (!metal || !clients || !strict || !gauge || !thermal || !seconds || !watchdog || !driverkit || !trace) return 0;
	if (clock_check && (!dvfs || !timing)) return 0;
#ifdef RAM_STORAGE_MANUAL
	if (!cooling || failures != named || failures != live || ((observe || failures) && !watchdog_trace)) return 0;
#endif
#endif
#endif
	return ufs && root && writes == RAM_STORAGE_WRITES &&
	       system == RAM_STORAGE_WRITES && data == RAM_STORAGE_WRITES;
}
#endif

#ifdef RAM_RADIO_STAGE
/* A separate, bounded APFS root for the signed modem. Restrict this to
 * loaders built for a single timed radio stage. No append, patch or DSU. */
#define RAM_RADIO_LIMIT (128ULL << 20)
static int
ram_radio_image(const uint8_t *root, uint64_t bytes)
{
	if (!root || bytes < 4096 || bytes > RAM_RADIO_LIMIT || (bytes & 4095)) return 0;
	if (root[32] != 'N' || root[33] != 'X' || root[34] != 'S' || root[35] != 'B' ||
	    root[36] || root[37] != 16 || root[38] || root[39]) return 0;
	uint64_t blocks = 0;
	for (unsigned i = 0; i < 8; i++) blocks |= (uint64_t)root[40 + i] << (i * 8);
	return blocks == bytes / 4096;
}

static int
ram_radio_args(const char *line)
{
	unsigned stage = 0, seconds = 0, root = 0, ufs = 0;
	if (!line) return 0;
	while (*line) {
		while (*line == ' ') line++;
		const char *end = line;
		while (*end && *end != ' ') end++;
#define ARG_IS(s) (starts_with(line, s) && (unsigned)(end - line) == sizeof(s) - 1)
		if (starts_with(line, "sm7125_radio=")) {
			if (!ARG_IS("sm7125_radio=" RAM_NAME(RAM_RADIO_STAGE)) || stage++) return 0;
		} else if (starts_with(line, "loader_return_after=")) {
			if (!ARG_IS("loader_return_after=" RAM_NAME(RAM_RADIO_SECONDS)) || seconds++) return 0;
		} else if (starts_with(line, "rd=")) {
			if (!ARG_IS("rd=md0") || root++) return 0;
		} else if (starts_with(line, "ufs=")) {
			if (!ARG_IS("ufs=0") || ufs++) return 0;
		} else if (starts_with(line, "lowdma=") || starts_with(line, "lowdma_mb=") || starts_with(line, "a618_draw=")) {
			return 0;
		}
#undef ARG_IS
		line = end;
	}
	return stage && seconds && root && ufs;
}
#endif

static int
ram_command(const char *cmd, int busy)
{
	/* Use exact names even where the standard dispatcher accepts prefixes. */
	if (starts_with(cmd, "getvar:") || str_eq(cmd, "upload") || str_eq(cmd, "oem log") ||
	    str_eq(cmd, "oem stop") || str_eq(cmd, "oem screenshot")) {
		return 1;
	}
	if (busy) {
		return 0;
	}
#ifdef RAM_RADIO_STAGE
	if (str_eq(cmd, "oem ramdisk") || str_eq(cmd, "oem ramdisk none")) return 1;
#endif
	if (starts_with(cmd, "download:")) {
		const char *p = cmd + 9;
		for (unsigned n = 0; n < 8; n++, p++) {
			if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F'))) {
				return 0;
			}
		}
		return *p == 0;
	}
	return str_eq(cmd, "oem run") || str_eq(cmd, "oem memmap") || str_eq(cmd, "reboot-bootloader");
}
#endif
