/* Optional AP/ADSP transport inventory. Read only the partition and
 * uncached entry headers in SMEM. Never open the DSP's crash text,
 * inspect a queue, allocate an item or signal the remote processor. */
#ifndef HAKIOS_SM7125_LPASS_H
#define HAKIOS_SM7125_LPASS_H

#include "smem.h"

/* A stable zero header can be uninitialized or unreadable. It is distinct
 * from a valid partition with no allocations and from a failed mapping. */
static const char *
sm7125_lpass_headers(struct hakios_smem part, uint32_t bytes[5], bool *empty)
{
	/* SMP2P (DSP and AP), GLINK descriptor and the two queues. */
	static const uint16_t ids[] = { 443, 429, 478, 479, 480 };
	static const struct smem_partition zero = { 0 };
	struct smem_partition h, end;
	struct smem_entry e, again;
	uint32_t at = sizeof(h);

	if (!hakios_smem_peek(&part, 0, &h, sizeof(h))) return "header read";
	if (!memcmp(&h, &zero, sizeof(h))) {
		if (!hakios_smem_peek(&part, 0, &end, sizeof(end)) || memcmp(&h, &end, sizeof(h))) return "header changed";
		return "zero header, initialization unknown";
	}
	if (memcmp(h.magic, "$PRT", 4)) return "partition magic";
	if (!((h.host0 == 0 && h.host1 == 2) || (h.host0 == 2 && h.host1 == 0))) return "host pair";
	if (h.size != part.size || h.free_uncached < at || h.free_uncached > h.free_cached ||
	    h.free_cached > h.size) return "partition bounds";
	*empty = h.free_uncached == at && h.free_cached == h.size;

	/* The top of the partition can also hold cached records. This probe
	 * makes no claim about them and needs no assumed cache-line size. */
	memset(bytes, 0, sizeof(ids) / sizeof(ids[0]) * sizeof(*bytes));
	for (unsigned n = 0; at < h.free_uncached; n++) {
		if (n == 128) return "entry limit";
		if (h.free_uncached - at < sizeof(e) || !hakios_smem_peek(&part, at, &e, sizeof(e))) return "entry read";
		if (!hakios_smem_peek(&part, at, &again, sizeof(again)) || memcmp(&e, &again, sizeof(e))) return "entry changed";
		if (e.canary != SMEM_CANARY || e.padding_data >= e.size) return "entry header";
		uint64_t next = (uint64_t)at + sizeof(e) + e.padding_header + e.size;
		if (next > h.free_uncached || (next & 7)) return "entry bounds";
		for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
			if (e.item != ids[i]) continue;
			if (bytes[i]) return "duplicate item";
			bytes[i] = e.size - e.padding_data;
		}
		at = (uint32_t)next;
	}
	if (!hakios_smem_peek(&part, 0, &end, sizeof(end)) || memcmp(&h, &end, sizeof(h))) return "header changed";
	return NULL;
}

static void
sm7125_lpass_survey(uint32_t stage)
{
	uint64_t pa = 0, limit = 0;
	uint32_t size = 0, bytes[5];
	const char *why = "SMEM geometry";
	bool empty = false;

	/* Only radio_preflight. Neither an absent partition nor an invalid
	 * record is a failure of the modem's separate preflight. */
	if (stage != 1) return;
	if ((SMEM_MEMORY & PAGE_MASK) || (SMEM_SIZE & PAGE_MASK) || SMEM_SIZE < PAGE_SIZE) goto unavailable;
	if (!atoll_smem_lookup(0, 2, &pa, &size, &limit)) {
		why = limit ? "no usable table entry" : "table unavailable";
		goto unavailable;
	}
	why = "table bounds";
	if ((pa & 7) || pa <= SMEM_MEMORY || limit > SMEM_MEMORY + SMEM_SIZE - SMEM_TABLE_SIZE ||
	    pa >= limit || size < sizeof(struct smem_partition) || size > limit - pa) goto unavailable;

	uint64_t base = pa & ~(uint64_t)PAGE_MASK;
	vm_size_t length = (pa - base + size + PAGE_MASK) & ~(uint64_t)PAGE_MASK;
	why = "window limit";
	if (length > CHUNK) goto unavailable;
	vm_offset_t mapping = ml_io_map_unmappable(base, length, WIMG_WCOMB);
	why = "mapping failed";
	if (!mapping) goto unavailable;
	struct hakios_smem part = { .at = (const volatile uint8_t *)(mapping + (pa - base)), .size = size };
	why = sm7125_lpass_headers(part, bytes, &empty);
	ml_io_unmap(mapping, length);
	if (!why) {
		hakios_say("sm7125-lpass: SMEM 0/2 uncached bytes 443=%u 429=%u 478=%u 479=%u 480=%u (0 absent)%s\n",
		    bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], empty ? " partition empty" : "");
		return;
	}
unavailable:
	hakios_say("sm7125-lpass: SMEM 0/2 unavailable (%s)\n", why);
}

#endif
