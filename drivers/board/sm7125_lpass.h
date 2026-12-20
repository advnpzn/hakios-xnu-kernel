/* Optional AP/ADSP transport inventory. Read only the partition and
 * uncached entry headers in SMEM. Never open the DSP's crash text,
 * inspect a queue, allocate an item or signal the remote processor. */
#ifndef HAKIOS_SM7125_LPASS_H
#define HAKIOS_SM7125_LPASS_H

#include "smem.h"

static bool
sm7125_lpass_headers(struct hakios_smem part, uint32_t bytes[5])
{
	/* SMP2P (DSP and AP), GLINK descriptor and the two queues. */
	static const uint16_t ids[] = { 443, 429, 478, 479, 480 };
	struct smem_partition h, end;
	struct smem_entry e, again;
	uint32_t at = sizeof(h);

	if (!hakios_smem_peek(&part, 0, &h, sizeof(h)) || memcmp(h.magic, "$PRT", 4) ||
	    !((h.host0 == 0 && h.host1 == 2) || (h.host0 == 2 && h.host1 == 0)) ||
	    h.size != part.size || h.free_uncached < at || h.free_uncached > h.free_cached ||
	    h.free_cached > h.size) return false;

	/* The top of the partition can also hold cached records. This probe
	 * makes no claim about them and needs no assumed cache-line size. */
	memset(bytes, 0, sizeof(ids) / sizeof(ids[0]) * sizeof(*bytes));
	for (unsigned n = 0; at < h.free_uncached; n++) {
		if (n == 128 || h.free_uncached - at < sizeof(e) ||
		    !hakios_smem_peek(&part, at, &e, sizeof(e)) ||
		    !hakios_smem_peek(&part, at, &again, sizeof(again)) || memcmp(&e, &again, sizeof(e)) ||
		    e.canary != SMEM_CANARY || e.padding_data >= e.size) return false;
		uint64_t next = (uint64_t)at + sizeof(e) + e.padding_header + e.size;
		if (next > h.free_uncached || (next & 7)) return false;
		for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
			if (e.item != ids[i]) continue;
			if (bytes[i]) return false;
			bytes[i] = e.size - e.padding_data;
		}
		at = (uint32_t)next;
	}
	return hakios_smem_peek(&part, 0, &end, sizeof(end)) && !memcmp(&h, &end, sizeof(h));
}

static void
sm7125_lpass_survey(uint32_t stage)
{
	uint64_t pa = 0;
	uint32_t size = 0, bytes[5];

	/* Only radio_preflight. Neither an absent partition nor an invalid
	 * record is a failure of the modem's separate preflight. */
	if (stage != 1) return;
	if ((SMEM_MEMORY & PAGE_MASK) || (SMEM_SIZE & PAGE_MASK) || SMEM_SIZE < PAGE_SIZE ||
	    !atoll_smem_find_part(0, 2, &pa, &size) || (pa & 7) || pa <= SMEM_MEMORY ||
	    pa >= SMEM_MEMORY + SMEM_SIZE - PAGE_SIZE || size < sizeof(struct smem_partition) ||
	    size > SMEM_MEMORY + SMEM_SIZE - PAGE_SIZE - pa) goto unavailable;

	uint64_t base = pa & ~(uint64_t)PAGE_MASK;
	vm_size_t length = (pa - base + size + PAGE_MASK) & ~(uint64_t)PAGE_MASK;
	if (length > CHUNK) goto unavailable;
	vm_offset_t mapping = ml_io_map_unmappable(base, length, WIMG_WCOMB);
	if (!mapping) goto unavailable;
	struct hakios_smem part = { .at = (const volatile uint8_t *)(mapping + (pa - base)), .size = size };
	bool ok = sm7125_lpass_headers(part, bytes);
	ml_io_unmap(mapping, length);
	if (ok) {
		hakios_say("sm7125-lpass: SMEM 0/2 uncached bytes 443=%u 429=%u 478=%u 479=%u 480=%u (0 absent)\n",
		    bytes[0], bytes[1], bytes[2], bytes[3], bytes[4]);
		return;
	}
unavailable:
	hakios_say("sm7125-lpass: SMEM 0/2 unavailable\n");
}

#endif
