/* Part of the loader (included by loader.c, not compiled alone): IEEE CRC-32 for GPT and the storage service's write/readback check.
 * The optional Arm instructions implement the same reflected polynomial.
 * CRC32C uses a different polynomial and does not apply to these blocks. */
#pragma once

static uint32_t
ufs_crc32_bytes(const uint8_t *p, uint64_t n, int hardware)
{
	uint32_t c = ~0u;
#if defined(__aarch64__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	if (hardware) {
		while (n && ((uintptr_t)p & 7u)) {
			__asm__ volatile (".arch_extension crc\n crc32b %w0, %w0, %w1" : "+r"(c) : "r"(*p));
			p++;
			n--;
		}
		while (n >= 8) {
			uint64_t word;
			__builtin_memcpy(&word, p, 8);
			__asm__ volatile (".arch_extension crc\n crc32x %w0, %w0, %1" : "+r"(c) : "r"(word));
			p += 8;
			n -= 8;
		}
	}
#else
	(void)hardware;
#endif
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
	}
	return ~c;
}
