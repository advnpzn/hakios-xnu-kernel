/* Part of the loader (included by loader.c, not compiled alone): optional USB diagnostics with storage services off. */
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
