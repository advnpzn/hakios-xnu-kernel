/* Part of the loader (included by loader.c, not compiled alone): validate the UFS Data window. */
/* HKSPLIT1, one private layout record at the end of the read-only area.
 * All integers are little endian. Block zero of each APFS container has
 * its own object checksum, size and container UUID. A stock Android disk,
 * a single full-size APFS container or an incomplete install cannot opt in. */
static int
storage_nx_matches(const uint8_t *block, uint64_t blocks, const uint8_t *uuid)
{
	uint32_t words[2];
	uint64_t a = 0, b = 0, n;
	const uint64_t mod = 0xffffffffULL;

	memcpy(&n, block + 40, 8);
	if (memcmp(block + 32, "NXSB\0\x10\0\0", 8) || n != blocks ||
	    memcmp(block + 72, uuid, 16)) return 0;
	/* APFS Fletcher-64. The two sums fit in 64 bits for this 4 KiB object. */
	for (unsigned off = 8; off < 4096; off += 4) {
		uint32_t w;
		memcpy(&w, block + off, 4);
		a += w;
		b += a;
	}
	words[0] = (uint32_t)(mod - (a + b) % mod);
	words[1] = (uint32_t)(mod - (a + words[0]) % mod);
	return !memcmp(block, words, 8);
}

static int
block_storage_layout(efi_block_io *bio, uint64_t blocks)
{
	uint64_t first = BLOCK_WRITE_FIRST, layout[4];
	uint8_t uuids[32];
	uint32_t id = bio->media->media_id;

	if (first < 2 || first >= blocks || first != RAM_STORAGE_DATA ||
	    EFI_ERROR(bio->read_blocks(bio, id, first - 1, 4096, block_buffer)) ||
	    memcmp(block_buffer, "HKSPLIT1", 8)) return 0;
	memcpy(layout, block_buffer + 8, sizeof(layout));
	memcpy(uuids, block_buffer + 40, sizeof(uuids));
	if (layout[0] != BLOCK_DARWIN_FIRST || layout[1] != first ||
	    !layout[2] || layout[2] >= first || layout[3] != blocks - first ||
	    !memcmp(uuids, uuids + 16, 16)) return 0;
	if (EFI_ERROR(bio->read_blocks(bio, id, 0, 4096, block_buffer)) ||
	    !storage_nx_matches(block_buffer, layout[2], uuids)) return 0;
	return !EFI_ERROR(bio->read_blocks(bio, id, first, 4096, block_buffer)) &&
	       storage_nx_matches(block_buffer, layout[3], uuids + 16);
}
