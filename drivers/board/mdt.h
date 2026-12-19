/*
 * A processor's firmware as Qualcomm splits it (Linux: drivers/soc/qcom/mdt_loader.c): a 32-bit ELF whose
 * header, table of segments and block of hashes and certificates are the file NAME.mdt, and whose loadable
 * segments are a file each, NAME.bNN for segment NN. The checks that a header is one, that a segment lies
 * in the memory reserved for the processor, and that the header file is nothing but those three parts:
 * once, for the drivers that hand an image to TrustZone (the audio DSP's, the Wi-Fi DSP's). The files come
 * from a RAM disk: nothing here trusts a count, an address or a size in them.
 */
#ifndef HAKIOS_MDT_H
#define HAKIOS_MDT_H

#include <libkern/libkern.h>
#include <mach/mach_types.h>

struct elf_segment {
	uint32_t type, offset, vaddr, paddr, file_size, memory_size, flags, align;
};
#define MDT_ELF_HEADER          52                              /* the ELF header; the table of segments follows it */
#define MDT_SEGMENT             32                              /* one entry of the table */
#define MDT_LOAD                1                               /* a segment's type: one that is loaded */
#define MDT_HASH(flags)         (((flags) >> 24 & 7) == 2)      /* the segment that is the block of hashes */
#define MDT_RELOCATABLE         (1u << 27)

/*
 * How many segments the header file describes, when it is one: a 32-bit little-endian ELF whose table of
 * segments is where this file reads it (right after the ELF header, entries of 32 bytes: what TrustZone
 * reads is then what was checked here), at least three segments (the header, the hashes, something to load)
 * and at most `most', its table inside the file, the file no larger than `largest' (what the driver hands
 * TrustZone in one piece). 0 when it is not.
 */
static inline uint32_t
mdt_segment_count(const uint8_t *header, uint64_t size, uint32_t most, uint64_t largest)
{
	uint32_t count;

	if (header == NULL || size < MDT_ELF_HEADER + 3 * MDT_SEGMENT || size > largest ||
	    memcmp(header, "\177ELF\1\1", 6) != 0) {
		return 0;
	}
	if ((header[28] | header[29] << 8 | header[30] << 16 | (uint32_t)header[31] << 24) != MDT_ELF_HEADER ||
	    (header[42] | header[43] << 8) != MDT_SEGMENT) {
		return 0;                       /* (e_phoff, e_phentsize: a table elsewhere, or of other entries) */
	}
	count = header[44] | header[45] << 8;
	if (count < 3 || count > most || MDT_ELF_HEADER + (uint64_t)MDT_SEGMENT * count > size) {
		return 0;
	}
	return count;
}

/* Segment i of the table (i below the count above). */
static inline void
mdt_segment(const uint8_t *header, uint32_t i, struct elf_segment *segment)
{
	memcpy(segment, header + MDT_ELF_HEADER + MDT_SEGMENT * i, sizeof(*segment));
}

/* Is this a segment that is loaded (and not the block of hashes)? */
static inline bool
mdt_loaded(const struct elf_segment *segment)
{
	return segment->type == MDT_LOAD && !MDT_HASH(segment->flags) && segment->memory_size != 0;
}

/* Does a loaded segment lie wholly in the memory [base, base + size), with no more in its file than in memory? */
static inline bool
mdt_within(const struct elf_segment *segment, uint64_t base, uint64_t size)
{
	return segment->paddr >= base && segment->file_size <= segment->memory_size &&
	       (uint64_t)segment->paddr - base <= size && segment->memory_size <= size - ((uint64_t)segment->paddr - base);
}

/* Do two stretches of memory [a, a + a_size) and [b, b + b_size) not overlap? (one segment not loaded over another) */
static inline bool
mdt_apart(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size)
{
	return (uint64_t)a + a_size <= b || (uint64_t)b + b_size <= a;
}

/*
 * Plan a PAS image before fetching any segments. The caller checked count with mdt_segment_count().
 * A relocatable image uses offsets from its lowest load address, even if the first entry is higher.
 * Fixed images must already start at the reservation. Keep both exclusive ends wide, including the
 * page rounding for PAS_MEM_SETUP. Only offsets from *origin are used for copying into the reservation.
 */
static inline bool
mdt_pas_layout(const uint8_t *header, uint32_t count, uint32_t base, uint32_t capacity, uint32_t *origin, uint32_t *span)
{
	struct elf_segment s, prior;
	uint64_t end = 0, extent;
	uint32_t lowest = ~0u;
	bool relocatable = false;

	if (base == 0 || (base | capacity) & 0xfff || (uint64_t)base + capacity > (1ull << 32)) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		mdt_segment(header, i, &s);
		if (!mdt_loaded(&s)) {
			if (s.type == MDT_LOAD && !MDT_HASH(s.flags) && s.file_size) {
				return false;
			}
			continue;
		}
		bool relocate = (s.flags & MDT_RELOCATABLE) != 0;
		uint64_t limit = (uint64_t)s.paddr + s.memory_size;
		if ((end && relocate != relocatable) || limit > (1ull << 32) || s.file_size > s.memory_size ||
		    ((s.paddr | s.memory_size) & 3)) {
			return false;
		}
		for (uint32_t j = 0; j < i; j++) {
			mdt_segment(header, j, &prior);
			if (mdt_loaded(&prior) && !mdt_apart(s.paddr, s.memory_size, prior.paddr, prior.memory_size)) {
				return false;
			}
		}
		relocatable = relocate;
		lowest = s.paddr < lowest ? s.paddr : lowest;
		end = limit > end ? limit : end;
	}
	if (end == 0 || (!relocatable && lowest != base) || (lowest & 0xfff)) {
		return false;
	}
	extent = (end - lowest + 0xfff) & ~0xfffull;
	if (extent > capacity) {
		return false;
	}
	*origin = lowest;
	*span = (uint32_t)extent;
	return true;
}

/*
 * Is the header file the ELF header, the table and the block of hashes, and nothing else: one segment of hashes
 * and only one, of some bytes, whose place in the file is right after the table, and the file ending with it?
 * `hashes': its size, or 0.
 */
static inline bool
mdt_header_whole(const uint8_t *header, uint32_t count, uint64_t size, uint32_t *hashes)
{
	struct elf_segment segment, found = { 0 };
	uint32_t seen = 0;

	for (uint32_t i = 0; i < count; i++) {
		mdt_segment(header, i, &segment);
		if (MDT_HASH(segment.flags)) {
			found = segment;
			seen++;
		}
	}
	*hashes = seen == 1 ? found.file_size : 0;
	return seen == 1 && found.file_size != 0 && found.offset == MDT_ELF_HEADER + (uint64_t)MDT_SEGMENT * count &&
	       MDT_ELF_HEADER + (uint64_t)MDT_SEGMENT * count + found.file_size == size;
}

/*
 * Some split MDTs retain the hash block's page-aligned offset in the original ELF. The .mdt
 * itself packs it directly behind the table. Verify the two metadata descriptors and the exact
 * packed file size. The caller passes the original bytes unchanged to PAS.
 */
static inline bool
mdt_header_packed(const uint8_t *header, uint32_t count, uint64_t size, uint32_t *hashes)
{
	struct elf_segment meta, hash, s;
	uint64_t table = MDT_ELF_HEADER + (uint64_t)MDT_SEGMENT * count;

	*hashes = 0;
	if (count < 3 || table >= size) {
		return false;
	}
	mdt_segment(header, 0, &meta);
	mdt_segment(header, 1, &hash);
	if (meta.type || meta.offset || meta.file_size != table || meta.memory_size || ((meta.flags >> 24) & 7) != 7 ||
	    hash.type || !MDT_HASH(hash.flags) || hash.align != 4096 || hash.offset != ((table + 4095) & ~4095ull) ||
	    !hash.file_size || hash.file_size > hash.memory_size || table + hash.file_size != size) {
		return false;
	}
	for (uint32_t i = 2; i < count; i++) {
		mdt_segment(header, i, &s);
		if (MDT_HASH(s.flags)) {
			return false;
		}
	}
	*hashes = hash.file_size;
	return true;
}

#endif /* HAKIOS_MDT_H */
