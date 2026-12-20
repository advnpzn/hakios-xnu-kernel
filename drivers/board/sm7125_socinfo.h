/* The six non-unique fields used to reproduce Gram's sensor sysfs inputs.
 * MiCode gram-q-oss drivers/soc/qcom/socinfo.c, socinfo_v0_1 through v0_6.
 * The existing radio window contains the global partition, not all SMEM.
 * Never map a second window, allocate an item or copy the whole record. */
#ifndef HAKIOS_SM7125_SOCINFO_H
#define HAKIOS_SM7125_SOCINFO_H

#include "smem.h"

static inline bool
sm7125_socinfo_read(struct hakios_smem window, uint32_t offset, uint32_t size, uint32_t values[6])
{
	static const uint8_t fields[] = { 0, 4, 8, 52, 56, 64 };
	struct smem_partition header;
	struct smem_item item = { 0 };

	/* The observed global partition has a nonzero page offset and only
	 * uncached allocations. Reject other layouts rather than guessing
	 * the cacheline size, or walking past the radio's capped mapping. */
	if (!offset || offset > window.size || size < sizeof(header) || size > window.size - offset) return false;
	window.size = offset + size;
	if (!hakios_smem_peek(&window, offset, &header, sizeof(header)) ||
	    memcmp(header.magic, "$PRT", 4) || header.host0 != SMEM_GLOBAL || header.host1 != SMEM_GLOBAL ||
	    header.size != size || header.free_uncached < sizeof(header) || header.free_uncached > size ||
	    header.free_cached != size ||
	    hakios_smem_items_of(&window, offset, 0, &item, 1, 137) != 1 ||
	    item.size < 68 || item.offset > offset + header.free_uncached ||
	    item.size > offset + header.free_uncached - item.offset) return false;

	/* ARM64 little-endian. Check the format before reading any other
	 * fields. Skip the build string, raw IDs and serial. */
	for (unsigned i = 0; i < sizeof(fields); i++) {
		if (!hakios_smem_peek(&window, (uint64_t)item.offset + fields[i], &values[i], sizeof(values[i]))) return false;
		if (!i && (values[0] < 6 || values[0] > 0xffff)) return false;
	}
	return true;
}

static inline void
sm7125_socinfo_report(uint32_t stage, struct hakios_smem window, uint32_t offset, uint32_t size)
{
	uint32_t a[6], b[6];
	if (stage != 9) return;
	if (!sm7125_socinfo_read(window, offset, size, a) || !sm7125_socinfo_read(window, offset, size, b) ||
	    memcmp(a, b, sizeof(a))) {
		hakios_say("sm7125-socinfo: unavailable\n");
		return;
	}
	hakios_say("sm7125-socinfo: {\"format\":%u,\"soc_id\":%u,\"version\":%u,\"hw_platform\":%u,"
	    "\"platform_version\":%u,\"platform_subtype_id\":%u}\n", a[0], a[1], a[2], a[3], a[4], a[5]);
}

#endif
