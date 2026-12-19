/* Little-endian /chosen property shared by the arm64 loader and XNU.
 * Only fully claimed banks below the contiguous bootstrap region go here.
 * The gap between banks must never be treated as managed RAM. */
#ifndef HAKIOS_RAM_H
#define HAKIOS_RAM_H

#define HAKIOS_EXTRA_RAM_KEY "hakios-extra-ram"
#define HAKIOS_EXTRA_RAM_BANKS 2
#define HAKIOS_EXTRA_RAM_LIMIT (512ULL << 20)
#define HAKIOS_EXTRA_RAM_SPAN (1ULL << 30)

struct hakios_ram_bank {
	uint64_t start;
	uint64_t end; /* exclusive */
};

static inline uint64_t
hakios_ram_bytes(const struct hakios_ram_bank *banks, unsigned int count, uint64_t primary, uint64_t mask)
{
	if (count == 0 || count > HAKIOS_EXTRA_RAM_BANKS) {
		return 0;
	}
	uint64_t total = 0, previous = 0;
	for (unsigned int i = 0; i < count; ++i) {
		uint64_t lo = banks[i].start, hi = banks[i].end;
		if (!lo || lo < previous || hi <= lo || hi > primary ||
		    primary - lo > HAKIOS_EXTRA_RAM_SPAN || ((lo | hi) & mask)) {
			return 0;
		}
		total += hi - lo;
		previous = hi;
	}
	return total <= HAKIOS_EXTRA_RAM_LIMIT ? total : 0;
}

static inline int
hakios_ram_has(const struct hakios_ram_bank *banks, unsigned int count, uint64_t addr)
{
	for (unsigned int i = 0; i < count; ++i) {
		if (addr >= banks[i].start && addr < banks[i].end) {
			return 1;
		}
	}
	return 0;
}
#endif
