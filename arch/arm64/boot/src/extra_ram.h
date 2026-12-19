/* Part of the loader (included by loader.c, not compiled alone): claim optional lower memory banks. */
/* Optional lower banks. This runs only after choose_window owns the main
 * region. The board bounds exclude firmware carveouts, and AllocateAddress
 * is authoritative even if the UEFI map changes during allocation. */
#include "../../kernel/hakios_ram.h"

static struct hakios_ram_bank extra_banks[HAKIOS_EXTRA_RAM_BANKS];

static int
extra_contains(uint64_t pa, uint64_t size)
{
	for (unsigned int i = 0; i < extra_bank_count; ++i) {
		const struct hakios_ram_bank *b = &extra_banks[i];
		if (pa >= b->start && pa < b->end && size <= b->end - pa) {
			return 1;
		}
	}
	return 0;
}

static void
claim_extra_ram(uint8_t *map, uint64_t capacity)
{
	uint64_t bytes = capacity, key, stride;
	uint32_t version;
	struct hakios_ram_bank available[2] = { {0, 0}, {0, 0} };
	const struct hakios_ram_bank limits[2] = {
		{RAM_EXTRA_START, PAYLOAD_BASE},
		{PAYLOAD_BASE + PAYLOAD_MAX_SIZE, RAM_EXTRA_END}
	};
	if (win_base != USB_KEEP_BELOW || low_dma || extra_bank_count ||
	    EFI_ERROR(BS->get_memory_map(&bytes, map, &key, &stride, &version)) ||
	    !valid_memory_map(bytes, capacity, stride)) {
		return;
	}
	for (uint64_t offset = 0; offset < bytes; offset += stride) {
		efi_memory_descriptor d;
		memcpy(&d, map + offset, sizeof(d));
		/* Only conventional write-back RAM, no runtime pages. */
		if (!conventional_ram(&d) || !(d.attribute & EFI_MEMORY_WB)) {
			continue;
		}
		uint64_t end = d.phys_start + (d.pages << 12);
		for (unsigned int i = 0; i < 2; ++i) {
			if (end <= limits[i].start || d.phys_start >= limits[i].end) {
				continue;
			}
			uint64_t lo = d.phys_start > limits[i].start ? d.phys_start : limits[i].start;
			uint64_t hi = end < limits[i].end ? end : limits[i].end;
			lo = (lo + PAGE_SIZE_MAX - 1) & ~(PAGE_SIZE_MAX - 1);
			hi &= ~(PAGE_SIZE_MAX - 1);
			if (lo < hi && hi - lo > available[i].end - available[i].start) {
				available[i] = (struct hakios_ram_bank){lo, hi};
			}
		}
	}
	for (unsigned int i = 0; i < 2; ++i) {
		uint64_t addr = available[i].start;
		uint64_t pages = (available[i].end - addr) >> 12;
		if (!pages) {
			continue;
		}
		extra_banks[extra_bank_count] = available[i];
		if (!hakios_ram_bytes(extra_banks, extra_bank_count + 1, win_base, PAGE_SIZE_MAX - 1)) {
			continue;
		}
		efi_status status = BS->allocate_pages(AllocateAddress, EfiLoaderData, pages, &addr);
		if (EFI_ERROR(status)) {
			print("ram: skipped %x, claim failed %x\n", available[i].start, status);
			continue;
		}
		if (addr != available[i].start) {
			BS->free_pages(addr, pages);
			continue;
		}
		print("ram: claimed %x to %x\n", addr, available[i].end);
		++extra_bank_count;
	}
}
