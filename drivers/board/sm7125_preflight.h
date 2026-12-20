/* SM7125 preflight. Its runtime buffers are reserved by UEFI, outside XNU.
 * Match the SMEM partition headers and each firmware file before startup.
 * The MSM sharedmem driver on SM7125 uses 4096-byte guards on both sides. */

#include "sm7125_lpass.h"

static bool
sm7125_partition(uint16_t a, uint16_t b)
{
	uint64_t pa = 0;
	uint32_t size = 0;
	if (!atoll_smem_find_part(a, b, &pa, &size) || size < sizeof(struct smem_partition_header) ||
	    pa < SMEM_MEMORY || pa + size > SMEM_MEMORY + SMEM_SIZE - 4096 || (pa & 3)) {
		hakios_say("sm7125-radio: no SMEM partition %u/%u\n", a, b);
		return false;
	}
	uint64_t base = pa & ~(uint64_t)PAGE_MASK;
	vm_size_t len = ((pa - base) + sizeof(struct smem_partition_header) + PAGE_MASK) & ~(uint64_t)PAGE_MASK;
	vm_offset_t map = ml_io_map_unmappable(base, len, WIMG_WCOMB);
	if (!map) return false;
	const struct smem_partition_header *p = (const struct smem_partition_header *)(map + pa - base);
	bool ok = !memcmp(p->magic, "$PRT", 4) && p->size == size &&
	    ((p->host0 == a && p->host1 == b) || (p->host0 == b && p->host1 == a)) &&
	    p->offset_free_uncached >= sizeof(*p) && p->offset_free_uncached <= p->offset_free_cached &&
	    p->offset_free_cached <= p->size;
	hakios_say("sm7125-radio: SMEM %u/%u at %#llx size %#x header %u/%u %#x low %#x high %#x ok %d\n",
	    a, b, pa, size, p->host0, p->host1, p->size, p->offset_free_uncached, p->offset_free_cached, ok);
	ml_io_unmap(map, len);
	return ok;
}

static bool
sm7125_check_radio(void)
{
	uint64_t pool = 0;
	uint32_t mb = 0;
	uint8_t header[52 + 64 * 32];
	off_t length = 0;
	hakios_say("sm7125-radio: begin stage %u\n", sm7125_radio);
	if (!hakios_battery_qg_ready()) {
		hakios_say("sm7125-radio: battery is not ready, leaving the modem off\n");
		return false;
	}
	if (!PE_parse_boot_argn("lowdma", &pool, sizeof(pool)) || !PE_parse_boot_argn("lowdma_mb", &mb, sizeof(mb)) ||
	    mb != 128 || pool < 0xb4000000ull || pool > 0xf8000000ull || (pool & (4096 - 1))) {
		hakios_say("sm7125-radio: unrecognized DMA pool %#llx + %u MiB\n", pool, mb);
		return false;
	}
	if (!sm7125_partition(0, 1) || !sm7125_partition(0xfffe, 0xfffe)) return false;
	if (hakios_board()->apcs.smem_lock && hakios_board()->adsp.memory_size) sm7125_lpass_survey(sm7125_radio);
	int db = sm7125_power_table(sm7125_selectors, sm7125_radio >= 4);
	if (db) {
		hakios_say("sm7125-radio: power table failed %d\n", db);
		return false;
	}
	if (fw_read("modem.mdt", 0, header, sizeof(header), &length) || length > 32768 ||
	    length < (off_t)sizeof(header) || memcmp(header, "\177ELF\1\1", 6) ||
	    header[28] != 52 || header[29] || header[30] || header[31] ||
	    header[42] != 32 || header[43] != 0 || header[44] < 2 || header[44] > 64 || header[45] != 0) {
		hakios_say("sm7125-radio: unexpected modem header size %lld\n", (long long)length);
		return false;
	}
	uint64_t min = ~0ull, max = 0;
	unsigned count = 0;
	for (unsigned i = 0; i < header[44]; i++) {
		struct elf32_phdr p;
		memcpy(&p, header + 52 + 32 * i, sizeof(p));
		if (!loadable(&p)) continue;
		uint64_t end = (uint64_t)p.paddr + p.memsz;
		if (!p.memsz || p.filesz > p.memsz || p.paddr < MPSS_MEMORY || end > MPSS_MEMORY + MPSS_MEMORY_SIZE) return false;
		for (unsigned j = 0; j < i; j++) {
			struct elf32_phdr prior;
			memcpy(&prior, header + 52 + 32 * j, sizeof(prior));
			if (loadable(&prior) && prior.paddr < end && p.paddr < (uint64_t)prior.paddr + prior.memsz) {
				hakios_say("sm7125-radio: overlapping firmware segments %u and %u\n", j, i);
				return false;
			}
		}
		if (p.filesz) {
			char name[24];
			snprintf(name, sizeof(name), "modem.b%02u", i);
			if (fw_read(name, 0, NULL, 0, &length) || length != p.filesz) {
				hakios_say("sm7125-radio: segment %u missing or truncated\n", i);
				return false;
			}
		}
		count++;
		min = MIN(min, p.paddr);
		max = MAX(max, end);
	}
	if (min != MPSS_MEMORY || max != min + MPSS_MEMORY_SIZE || count != hakios_board()->mpss_pas.segments) return false;
	uint64_t bytes = RMTFS_ASSIGN_SIZE + 8192;
	uint64_t dma = radio_dma_take(bytes, &sm7125_rmtfs_window);
	if (!sm7125_rmtfs_window || dma < pool || dma + bytes > pool + ((uint64_t)mb << 20) || (dma & PAGE_MASK)) return false;
	memset(sm7125_rmtfs_window, 0, (size_t)bytes);
	sm7125_rmtfs = dma + 4096;
	hakios_say("sm7125-radio: preflight passed, segments %u span %#llx RMTFS %#llx + %#llx\n",
	    count, max - min, sm7125_rmtfs, RMTFS_ASSIGN_SIZE);
	return true;
}
