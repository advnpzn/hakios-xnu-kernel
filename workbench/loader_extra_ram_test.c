/* Exercise the loader and the kernel's shared range checks with synthetic
 * UEFI maps. Each scenario runs with a fresh loader, like loader_window_test. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "efi.h"

#define PAYLOAD_BASE       0xb0000000ULL
#define USB_KEEP_BELOW     0xc0000000ULL
#define RAM_EXTRA_START    0xa1800000ULL
#define RAM_EXTRA_END      0xbcc00000ULL
#define LOADER_RAM_ONLY    1
#define RAM_STORAGE_PARTITION userdata
#include "src/conventions.h"

static efi_boot_services *BS;
struct payload_info { uint64_t forced_base; };
static void print(const char *fmt, ...) { (void)fmt; }
static void format_into(char *buf, size_t size, const char *fmt, ...) { (void)buf; (void)size; (void)fmt; }
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "src/window.c"
#include "src/extra_ram.h"

#define MIB (1ULL << 20)
#define END 0x1ff27d000ULL
#define TX  0xbcb00000ULL
#define UPPER (PAYLOAD_BASE + PAYLOAD_MAX_SIZE)
#define MASK (PAGE_SIZE_MAX - 1)

static efi_memory_descriptor entries[12];
static unsigned int used, calls, claims, dma, returned, deny, relocate, broken;
static const struct payload_info payload;

static void
add(uint64_t start, uint64_t end, uint64_t attr)
{
	assert(used < sizeof(entries) / sizeof(entries[0]));
	entries[used++] = (efi_memory_descriptor){
		.type = EfiConventionalMemory, .phys_start = start, .pages = (end - start) >> 12, .attribute = attr
	};
}

static efi_status EFIAPI
get_map(uint64_t *size, void *map, uint64_t *key, uint64_t *stride, uint32_t *version)
{
	++calls;
	*key = calls;
	*version = 1;
	*stride = sizeof(entries[0]) + 8;
	assert(used * *stride <= *size);
	for (unsigned int i = 0; i < used; ++i) {
		memcpy((uint8_t *)map + i * *stride, &entries[i], sizeof(entries[0]));
	}
	*size = used * *stride;
	if (calls == 2) {
		switch (broken) {
		case 1: *stride = 0; break;
		case 2: *stride = sizeof(entries[0]) - 1; break;
		case 3: --*size; break;
		case 4: *size = 128 * 1024; break;
		case 5: return EFI_BUFFER_TOO_SMALL;
		}
	}
	return 0;
}

static efi_status EFIAPI
allocate(int how, int type, uint64_t pages, uint64_t *addr)
{
	assert(pages && type == EfiLoaderData);
	if (how == AllocateMaxAddress) {
		assert(pages == LOW_DMA_SIZE >> 12);
		++dma;
		*addr = UPPER;
		return 0;
	}
	assert(how == AllocateAddress);
	++claims;
	if (claims > 1) {
		uint64_t end = *addr + (pages << 12);
		assert(calls == 2 && *addr >= RAM_EXTRA_START && end <= RAM_EXTRA_END);
		assert(end <= PAYLOAD_BASE || *addr >= UPPER);
		assert(!((*addr | end) & MASK));
	}
	if (relocate == claims) {
		*addr += PAGE_SIZE_MAX;
	}
	return (deny & (1u << claims)) ? EFI_ERROR_BIT | 9 : 0;
}

static efi_status EFIAPI
release(uint64_t addr, uint64_t pages)
{
	assert(addr == RAM_EXTRA_START + PAGE_SIZE_MAX && pages == (232 * MIB) >> 12);
	++returned;
	return 0;
}

static void
gram_map(void)
{
	add(0xa1798000, PAYLOAD_BASE, EFI_MEMORY_WB);
	add(UPPER, TX, EFI_MEMORY_WB);
	add(USB_KEEP_BELOW, END, EFI_MEMORY_WB);
}

static void
gram(void)
{
	gram_map();
	assert(choose_window(&payload));
	assert(win_base == USB_KEEP_BELOW && win_base + win_size == (END & ~MASK));
	assert(claims == 3 && calls == 2 && extra_bank_count == 2 && !dma && !low_dma);
	assert(hakios_ram_bytes(extra_banks, 2, win_base, MASK) == 371 * MIB);
	assert(extra_contains(RAM_EXTRA_START, 232 * MIB) && extra_contains(UPPER, 139 * MIB));
	assert(!extra_contains(PAYLOAD_BASE - 1, 2) && !extra_contains(TX, 1) && !extra_contains(UPPER, ~0ULL));
	assert(choose_window(&payload) && calls == 2 && claims == 3);
}

static void
fragmented(void)
{
	add(UPPER, TX, EFI_MEMORY_RUNTIME | EFI_MEMORY_WB);
	add(RAM_EXTRA_START, 0xa2000000, 0);
	add(0xa2000000, 0xa7000000, EFI_MEMORY_WB);
	entries[used - 1].type = 0;
	add(0xa7001000, 0xa7200000, EFI_MEMORY_WB);
	add(0xa7301000, 0xa88ff000, EFI_MEMORY_WB);
	add(RAM_EXTRA_START, 0, EFI_MEMORY_WB); /* wraps */
	add(USB_KEEP_BELOW, END, EFI_MEMORY_WB);
	assert(choose_window(&payload) && extra_bank_count == 1 && claims == 2);
	assert(extra_banks[0].start == 0xa7304000 && extra_banks[0].end == 0xa88fc000);
}

static void
one_rejected(void)
{
	gram_map();
	deny = 1 << 2;
	assert(choose_window(&payload) && !dma && claims == 3 && extra_bank_count == 1);
	assert(extra_banks[0].start == UPPER && !extra_contains(RAM_EXTRA_START, 1));
}

static void
unexpected_address(void)
{
	gram_map();
	relocate = 2;
	assert(choose_window(&payload) && returned == 1 && extra_bank_count == 1);
	assert(extra_banks[0].start == UPPER);
}

static void
none_available(void)
{
	gram_map();
	deny = (1 << 2) | (1 << 3);
	assert(choose_window(&payload) && dma == 1 && claims == 3 && !extra_bank_count);
}

static void
primary_failed(void)
{
	gram_map();
	deny = 1 << 1;
	assert(!choose_window(&payload) && calls == 1 && claims == 1 && !dma && !extra_bank_count);
}

static void
different_primary(void)
{
	add(RAM_EXTRA_START, PAYLOAD_BASE, EFI_MEMORY_WB);
	add(0x100000000ULL, END, EFI_MEMORY_WB);
	assert(choose_window(&payload) && calls == 1 && claims == 1 && dma == 1 && !extra_bank_count);
	assert(win_base == 0x100000000ULL && win_size == 4064 * MIB);
}

static void
bad_map(void)
{
	gram_map();
	for (broken = 1; broken <= 5; ++broken) {
		calls = 1;
		win_base = USB_KEEP_BELOW;
		uint8_t map[1024];
		claim_extra_ram(map, sizeof(map));
		assert(!claims && !extra_bank_count);
	}
}

static void
bad_handoff(void)
{
	struct hakios_ram_bank banks[2] = {{ RAM_EXTRA_START, PAYLOAD_BASE }, { UPPER, TX }};
	assert(!hakios_ram_bytes(banks, 0, USB_KEEP_BELOW, MASK));
	assert(!hakios_ram_bytes(banks, 3, USB_KEEP_BELOW, MASK));
	assert(!hakios_ram_has(banks, 2, PAYLOAD_BASE) && !hakios_ram_has(banks, 2, TX));
	assert(hakios_ram_has(banks, 2, UPPER) && hakios_ram_has(banks, 2, PAYLOAD_BASE - 1));
	const struct hakios_ram_bank invalid[] = {
		{ 0, TX }, { PAYLOAD_BASE - PAGE_SIZE_MAX, TX }, { UPPER, UPPER },
		{ UPPER, USB_KEEP_BELOW + PAGE_SIZE_MAX }, { UPPER + 1, TX }, { UPPER, TX - 1 }
	};
	for (unsigned int i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
		banks[1] = invalid[i];
		assert(!hakios_ram_bytes(banks, 2, USB_KEEP_BELOW, MASK));
	}
	banks[0] = (struct hakios_ram_bank){0x70000000, 0x71000000};
	assert(!hakios_ram_bytes(banks, 1, USB_KEEP_BELOW, MASK));
	banks[0] = (struct hakios_ram_bank){0x80000000, PAYLOAD_BASE};
	assert(!hakios_ram_bytes(banks, 1, USB_KEEP_BELOW, MASK));
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{"gram", gram}, {"fragmented", fragmented}, {"one_rejected", one_rejected},
		{"unexpected_address", unexpected_address}, {"none_available", none_available},
		{"primary_failed", primary_failed}, {"different_primary", different_primary},
		{"bad_map", bad_map}, {"bad_handoff", bad_handoff}
	};
	static efi_boot_services services = { .get_memory_map = get_map, .allocate_pages = allocate, .free_pages = release };
	BS = &services;
	for (unsigned int i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); ++i) {
		if (argc == 1) {
			puts(scenarios[i].name);
		} else if (!strcmp(argv[1], scenarios[i].name)) {
			scenarios[i].run();
			printf("%-30s ok\n", argv[1]);
			return 0;
		}
	}
	return argc == 1 ? 0 : 2;
}
