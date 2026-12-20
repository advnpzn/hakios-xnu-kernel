/* Independent of a device package and vendor files. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "board/sm7125_glink.h"
#define WP_BUF 2048u
#include "board/wcn3990_scan.h"
#include "fakekernel.h"
#include "board/loc.c"

/* The radio service thread calls the actual LOC client. No transport, file or device is opened here. */
static uint32_t sm7125_radio;
static bool sm7125_en0_up, g_modem_crashed, have_loc;
static int sm7125_engine, sm7125_tracking, sm7125_heard, sm7125_gps;
#define HAKIOS_HAS_GNSS_QMI_LOC 1
#define hakios_board_has(feature) ((feature) == HAKIOS_HAS_GNSS_QMI_LOC && have_loc)
#define hakios_say printf
static int
tftp_file(const char *path, uint64_t offset, void *buffer, int length, uint64_t *size)
{
	return ENOENT;
}

static uint8_t sent[4];
static unsigned sends;
static bool
tftp_send_to(uint32_t node, uint32_t port, uint32_t source, const uint8_t *data, size_t n)
{
	if (n < 7 || sends >= sizeof(sent)) return false;
	sent[sends++] = data[3];
	return true;
}
#include "board/sm7125_gnss.h"
#undef hakios_say
static char socinfo_line[400];
#define hakios_say(...) snprintf(socinfo_line, sizeof(socinfo_line), __VA_ARGS__)
#include "board/sm7125_socinfo.h"

/* A synthetic AP/ADSP partition in a single non-page-aligned slice.
 * Only reads of the six item headers and the partition header are allowed. */
#define SMEM_MEMORY 0x400000ull
#define SMEM_SIZE 0x200000u
#define CHUNK 0x100000u
#define WIMG_WCOMB 6u
enum { LP_OFFSET = 32, LP_SIZE = 512, LP_STEP = 40 };
static uint8_t lp_page[PAGE_SIZE];
static uint64_t lp_pa = SMEM_MEMORY + PAGE_SIZE + LP_OFFSET;
static uint32_t lp_size = LP_SIZE;
static const uint64_t lp_last_page = SMEM_MEMORY + SMEM_SIZE - PAGE_SIZE;
static uint64_t lp_table = SMEM_MEMORY + SMEM_SIZE - SMEM_TABLE_SIZE;
static unsigned lp_lookups, lp_maps, lp_unmaps, lp_peeks, lp_change;
static bool lp_bad, lp_fail_map;

static bool
atoll_smem_lookup(uint16_t a, uint16_t b, uint64_t *pa, uint32_t *size, uint64_t *table)
{
	lp_lookups++;
	if (a || b != 2) lp_bad = true;
	if (!lp_table) return false;
	*table = lp_table;
	*pa = lp_pa;
	*size = lp_size;
	return lp_pa != 0;
}

static vm_offset_t
ml_io_map_unmappable(vm_offset_t pa, vm_size_t size, unsigned flags)
{
	lp_maps++;
	if (pa != lp_pa - LP_OFFSET || size != PAGE_SIZE || flags != WIMG_WCOMB) lp_bad = true;
	return lp_fail_map ? 0 : (vm_offset_t)lp_page;
}

static void
ml_io_unmap(vm_offset_t addr, vm_size_t size)
{
	if (addr != (vm_offset_t)lp_page || size != PAGE_SIZE) lp_bad = true;
	lp_unmaps++;
}

static bool
lp_peek(const struct hakios_smem *part, uint64_t off, void *dst, uint32_t size)
{
	const unsigned start = sizeof(struct smem_partition);
	if (part->at != lp_page + LP_OFFSET || part->size != LP_SIZE ||
	    (off == 0 ? size != start : off < start || (off - start) % LP_STEP ||
	    (off - start) / LP_STEP >= 6 || size != sizeof(struct smem_entry))) {
		lp_bad = true;
		return false;
	}
	if (!hakios_smem_peek(part, off, dst, size)) return false;
	if (++lp_peeks == lp_change) ((uint8_t *)dst)[0] ^= 1;
	return true;
}
#define hakios_smem_peek lp_peek
#include "board/sm7125_lpass.h"
#undef hakios_smem_peek
#undef WIMG_WCOMB
#undef CHUNK
#undef SMEM_SIZE
#undef SMEM_MEMORY

#undef hakios_say

struct platform { uint64_t fb_base, io_base, io_size, qcom_restart_reason; };
static struct platform selected = { 0x12340000, 0x4000, 0x1000, 0x4100 };
#define LOADER_RAM_ONLY 1
#ifndef RAM_RADIO_STAGE
#define RAM_RADIO_STAGE 3
#endif
#define RAM_RADIO_SECONDS 300
#define RAM_PLATFORM selected
#define RAM_WIDTH 1200
#define RAM_HEIGHT 1920
#define RAM_STRIDE 4864
static int starts_with(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }
static int str_eq(const char *a, const char *b) { return !strcmp(a, b); }
#include "src/ram_only.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static int
lpass(void)
{
	const uint16_t ids[] = { 443, 423, 478, 429, 480, 479 };
	uint8_t *part = lp_page + LP_OFFSET, saved[LP_SIZE];
	struct smem_partition h = { .magic = { '$', 'P', 'R', 'T' }, .host0 = 2, .host1 = 0, .size = LP_SIZE,
	    .free_uncached = sizeof(h) + 6 * LP_STEP, .free_cached = LP_SIZE - 16 };
	struct smem_entry e = { .canary = SMEM_CANARY, .size = 24 };
	memset(part, 0x5a, LP_SIZE);
	memcpy(part, &h, sizeof(h));
	for (unsigned i = 0; i < 6; i++) {
		e.item = ids[i];
		e.padding_data = i;
		memcpy(part + sizeof(h) + i * LP_STEP, &e, sizeof(e));
	}
	memcpy(saved, part, LP_SIZE);
	for (unsigned stage = 0; stage <= 9; stage++) if (stage != 1) sm7125_lpass_survey(stage);
	CHECK(!lp_lookups && !lp_maps && !lp_peeks && !socinfo_line[0]);
	sm7125_lpass_survey(1);
	CHECK(!strcmp(socinfo_line, "sm7125-lpass: SMEM 0/2 uncached bytes 443=24 429=21 478=22 479=19 480=20 (0 absent)\n"));
	CHECK(lp_lookups == 1 && lp_maps == 1 && lp_unmaps == 1 && !lp_bad && !memcmp(saved, part, LP_SIZE));
	const unsigned reads = lp_peeks;
	for (unsigned i = 0; i < 2; i++) {
		lp_change = i ? reads : 3;
		lp_peeks = 0;
		sm7125_lpass_survey(1);
		CHECK(strstr(socinfo_line, i ? "header changed" : "entry changed"));
	}
	lp_change = 0;
	memset(part, 0, sizeof(h));
	unsigned peeks = lp_peeks;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "zero header") && lp_peeks == peeks + 2);
	h.host0 = 0; h.host1 = 2;
	h.free_uncached = sizeof(h);
	memcpy(part, &h, sizeof(h));
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "443=0 429=0 478=0 479=0 480=0") && !strstr(socinfo_line, "partition empty"));
	h.free_cached = LP_SIZE;
	memcpy(part, &h, sizeof(h));
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "partition empty"));
	for (unsigned i = 0; i < 9; i++) {
		memcpy(part, saved, LP_SIZE);
		memcpy(&h, part, sizeof(h));
		memcpy(&e, part + sizeof(h), sizeof(e));
		switch (i) {
		case 0: h.host0 = 1; break;
		case 1: h.free_cached = h.free_uncached - 1; break;
		case 2: h.free_uncached--; break;
		case 3: h.size--; break;
		case 4: e.canary = 0; break;
		case 5: e.size = ~0u; break;
		case 6: e.padding_data = e.size; break;
		case 7: e.padding_header = 0xffff; break;
		case 8: e.item = 479; break; /* duplicate */
		}
		memcpy(part, &h, sizeof(h));
		memcpy(part + sizeof(h), &e, sizeof(e));
		sm7125_lpass_survey(1);
		const char *reasons[] = { "host pair", "partition bounds", "entry bounds", "partition bounds",
		    "entry header", "entry bounds", "entry header", "entry bounds", "duplicate item" };
		CHECK(strstr(socinfo_line, reasons[i]));
	}
	CHECK(!lp_bad && lp_maps == lp_unmaps);
	/* XNU has 16 KiB pages. A valid slice can precede the 4 KiB table
	 * on the very same page. Only the returned table boundary counts. */
	memcpy(part, saved, LP_SIZE);
	lp_pa = lp_last_page + LP_OFFSET;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "443=24") && !lp_bad && lp_maps == lp_unmaps);
	uint64_t normal_table = lp_table;
	lp_table = lp_last_page;
	unsigned before = lp_maps;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "table bounds") && lp_maps == before);
	lp_table = normal_table;
	lp_fail_map = true;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "mapping failed") && lp_maps == lp_unmaps + 1);
	unsigned maps = lp_maps;
	lp_size = ~0u;
	sm7125_lpass_survey(1);
	lp_size = LP_SIZE;
	lp_pa = ~7ull;
	sm7125_lpass_survey(1);
	lp_pa = 0;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "no usable table entry"));
	lp_table = 0;
	sm7125_lpass_survey(1);
	CHECK(strstr(socinfo_line, "table unavailable"));
	CHECK(lp_maps == maps && !lp_bad);
	return 0;
}

static int
socinfo(void)
{
	/* Only a slice of SMEM is mapped, with 16 bytes before the partition.
	 * Fill all unrequested fields with a marker. No file or device access. */
	enum { OFFSET = 16, SIZE = 384 };
	uint8_t bytes[OFFSET + SIZE], copy[sizeof(bytes)];
	struct hakios_smem area = { bytes, sizeof(bytes) };
	struct smem_entry entry = { .canary = SMEM_CANARY, .item = 137, .size = 112, .padding_data = 4 };
	struct smem_partition header = { .magic = { '$', 'P', 'R', 'T' }, .host0 = SMEM_GLOBAL, .host1 = SMEM_GLOBAL, .size = SIZE,
	    .free_uncached = sizeof(header) + sizeof(entry) + entry.size, .free_cached = SIZE };
	uint32_t fields[6], data[28];
	uint8_t *first = bytes + OFFSET + sizeof(header);
	memset(data, 0x5a, sizeof(data));
	data[0] = 16; data[1] = 123; data[2] = 65537; data[13] = 34; data[14] = 65538; data[16] = 3;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes + OFFSET, &header, sizeof(header));
	memcpy(first, &entry, sizeof(entry));
	memcpy(first + sizeof(entry), data, sizeof(data));
	memcpy(copy, bytes, sizeof(bytes));
	for (unsigned i = 0; i < 9; i++) sm7125_socinfo_report(i, area, OFFSET, SIZE);
	CHECK(!socinfo_line[0]);
	sm7125_socinfo_report(9, area, OFFSET, SIZE);
	CHECK(!strcmp(socinfo_line, "sm7125-socinfo: {\"format\":16,\"soc_id\":123,\"version\":65537,"
	    "\"hw_platform\":34,\"platform_version\":65538,\"platform_subtype_id\":3}\n"));
	CHECK(!memcmp(bytes, copy, sizeof(bytes)));
	CHECK(!sm7125_socinfo_read(area, 0, SIZE, fields));
	CHECK(!sm7125_socinfo_read(area, ~0u, SIZE, fields));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE + 1, fields));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE - 1, fields));
	area.size--;
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields));
	area.size++;
	first[sizeof(entry)] = 5;
	sm7125_socinfo_report(9, area, OFFSET, SIZE);
	CHECK(!strcmp(socinfo_line, "sm7125-socinfo: unavailable\n"));
	memcpy(bytes, copy, sizeof(bytes));
	first[sizeof(entry) + 2] = 1;
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields));
	memcpy(bytes, copy, sizeof(bytes));
	entry.padding_data = 45; /* only 67 bytes */
	memcpy(first, &entry, sizeof(entry));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields));
	memcpy(bytes, copy, sizeof(bytes));
	header.host0 = 0;
	memcpy(bytes + OFFSET, &header, sizeof(header));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields));
	header.host0 = SMEM_GLOBAL;
	header.free_cached--;
	memcpy(bytes + OFFSET, &header, sizeof(header));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields));
	header.free_cached++;
	memcpy(bytes + OFFSET + header.free_uncached, first, sizeof(entry) + entry.size);
	header.free_uncached += sizeof(entry) + entry.size;
	memcpy(bytes + OFFSET, &header, sizeof(header));
	CHECK(!sm7125_socinfo_read(area, OFFSET, SIZE, fields)); /* ambiguous duplicate */
	return 0;
}

static int
combined(void)
{
	const uint8_t sky[] = {4, 0, 0, LOC_SV_INFO, 0, 4, 0, 0x10, 1, 0, 0};
	boot_args = "loader_return_after=300";
	for (unsigned i = 0; i <= 10; i++) CHECK(sm7125_loc_stage(i) == (i == 3 || i == 9));
	sm7125_radio = 9;
	qmi_loc_init();
	CHECK(!qmi_loc.ready);   /* no GNSS feature */
	have_loc = true;
	sm7125_radio = 8;
	qmi_loc_init();
	CHECK(!qmi_loc.ready);   /* ordinary Wi-Fi */
	sm7125_radio = 9;
	qmi_loc_init();
	CHECK(qmi_loc.ready && !qmi_loc.client.connected && !sm7125_engine);
	qmi_loc.server(qmi_loc.context, true, QMI_LOC_SERVICE, 1, 0, 1, 2);
	for (int i = 0; i < 3; i++) qmi_loc_pump();
	CHECK(qmi_loc.client.running && sends == 3 && sent[0] == LOC_REGISTER_EVENTS &&
	    sent[1] == LOC_SET_OPERATION_MODE && sent[2] == LOC_START);
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	CHECK(qmi_loc.client.state.sky_reports == 1 && !qmi_loc.sky_while_up);
	sm7125_en0_up = true;
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	qmi_loc_changed(NULL, &qmi_loc.client.state);  /* same count twice */
	sm7125_en0_up = false;
	qmi_loc.receive(qmi_loc.context, 1, 2, sky, sizeof(sky));
	CHECK(qmi_loc.client.state.sky_reports == 3 && qmi_loc.sky_while_up == 1 && !get("sm7125_solution"));
	CHECK(!sm7125_heard && !sm7125_tracking && !sm7125_gps);
	qmi_loc.stop = mach_absolute_time();
	qmi_loc_pump();
	qmi_loc_pump();
	CHECK(qmi_loc.closed && !qmi_loc.client.running && sends == 4 && sent[3] == LOC_STOP);
	return 0;
}

/* A local QMI packet fixture. Numeric values exist only in this host test. */
enum position_case {
	VALID, INTERMEDIATE, NO_STATUS, WRONG_SESSION, FAILURE, NO_IDS, TRUNCATED_IDS,
	BAD_RADIUS, BAD_ANGLE, INJECTED, REFERENCE, CELL, DUPLICATE_STATUS
};

static void
position(enum position_case which)
{
	uint8_t frame[128] = {4, 0, 0, LOC_POSITION_REPORT};
	size_t n = 7;
	if (which != NO_STATUS) n += put_tlv(frame + n, 1, which == FAILURE ? 3 : which == INTERMEDIATE, 4);
	if (which == DUPLICATE_STATUS) n += put_tlv(frame + n, 1, 0, 4);
	n += put_tlv(frame + n, 2, which == WRONG_SESSION ? 2 : 1, 1);
	n += put_tlv(frame + n, 0x10, which == BAD_ANGLE ? 0x7ff8000000000000ull : 0x3ff0000000000000ull, 8);
	n += put_tlv(frame + n, 0x11, 0x4000000000000000ull, 8);
	n += put_tlv(frame + n, 0x12, which == BAD_RADIUS ? 0x7f800000 : 0x40000000, 4);
	n += put_tlv(frame + n, 0x1a, 0x7fc00000, 4);
	n += put_tlv(frame + n, 0x23, which == INJECTED ? 0x21 : which == REFERENCE ? 0x11 : which == CELL ? 2 : 1, 4);
	if (which != NO_IDS) n += put_tlv(frame + n, 0x2c, 0x000f000702ull, which == TRUNCATED_IDS ? 1 : 5);
	frame[5] = (uint8_t)(n - 7);
	qmi_loc.receive(qmi_loc.context, 1, 2, frame, n);
}

static int
snapshot(void)
{
	uint8_t engine[] = {4, 0, 0, LOC_ENGINE_STATE, 0, 7, 0, 1, 4, 0, 1, 0, 0, 0};
	struct hakios_sm7125_gnss s;
	CHECK(!hakios_sm7125_gnss_snapshot(NULL));
	CHECK(!hakios_sm7125_gnss_snapshot(&s) && s.age_ms == -1 && !s.fix.valid);
	boot_args = "loader_return_after=300";
	sm7125_radio = 3;
	have_loc = true;
	qmi_loc_init();
	qmi_loc.server(qmi_loc.context, true, QMI_LOC_SERVICE, 1, 0, 1, 2);
	for (int i = 0; i < 3; i++) qmi_loc_pump();
	position(VALID);  /* no engine ON yet */
	CHECK(!get("sm7125_solution"));
	qmi_loc.receive(qmi_loc.context, 1, 2, engine, sizeof(engine));
	CHECK(!get("sm7125_solution"));
	for (int i = NO_STATUS; i <= DUPLICATE_STATUS; ++i) {
		position(VALID);
		CHECK(hakios_sm7125_gnss_snapshot(&s) && s.fix.valid && s.fix.version == 2 &&
		    s.technology == 1 && s.used == 2 && s.fix.satellites == 2);
		CHECK(s.fix.lat == 0x3ff0000000000000ull && s.fix.lon == 0x4000000000000000ull &&
		    s.fix.hacc == 0x40000000 && !s.fix.has && !s.fix.alt);
		position((enum position_case)i);
		CHECK(!hakios_sm7125_gnss_snapshot(&s) && !s.fix.valid && !s.fix.lat && !s.fix.lon);
	}
	position(INTERMEDIATE);
	CHECK(hakios_sm7125_gnss_snapshot(&s) && s.session_status == 1 && get("sm7125_used") == 2);
	uint64_t at = s.received_at;
	sm7125_last_loc.received_at = at - 3 * NSEC_PER_SEC;
	qmi_loc_changed(NULL, &qmi_loc.client.state);  /* unrelated event cannot refresh the fix */
	CHECK(!hakios_sm7125_gnss_snapshot(&s) && !s.fix.valid && !s.fix.lat && s.age_ms >= 3000);
	CHECK(!get("sm7125_solution") && get("sm7125_report_age_ms") >= 3000);
	sm7125_last_loc.received_at = at + 60 * NSEC_PER_SEC;
	CHECK(!hakios_sm7125_gnss_snapshot(&s) && s.age_ms == -1);
	position(VALID);
	CHECK(get("sm7125_solution"));
	engine[10] = 2;
	qmi_loc.receive(qmi_loc.context, 1, 2, engine, sizeof(engine));
	CHECK(!hakios_sm7125_gnss_snapshot(&s) && s.age_ms == -1);
	engine[10] = 1;
	qmi_loc.receive(qmi_loc.context, 1, 2, engine, sizeof(engine));
	CHECK(!get("sm7125_solution"));
	position(VALID);
	CHECK(get("sm7125_solution"));
	qmi_loc.server(qmi_loc.context, false, QMI_LOC_SERVICE, 1, 0, 1, 2);
	CHECK(!get("sm7125_solution") && !get("sm7125_used"));
	return 0;
}

static int
scan(void)
{
	struct wcn3990_visits visits = {0};
	for (unsigned i = 0; i < WP_NCHAN; ++i) wcn3990_visit(&visits, wp_chans[i]);
	CHECK(visits.band24 == 13 && visits.band5 == 25);
	CHECK(wcn3990_mhz(40) == 5200 && wcn3990_mhz(1) == 2412);
	wcn3990_visit(&visits, 40);
	wcn3990_visit(&visits, 0);
	wcn3990_visit(&visits, 0xffffffffu);
	CHECK(visits.band24 == 13 && visits.band5 == 25);

	static struct wcn3990_bss table[WCN3990_BSS_MAX];
	unsigned count = 0;
	uint8_t fr[WP_BUF] = {0x80};
	/* Hidden beacon followed by a named response with different capabilities. */
	CHECK(wcn3990_observe(table, &count, fr, 38, 1, -68));
	CHECK(count == 1 && !table[0].ssid_len);
	fr[0] = 0x50;
	fr[34] = 1;
	fr[37] = 3;
	fr[38] = 0xc2;
	fr[39] = 0x80;
	fr[40] = '?';
	fr[41] = 3;
	fr[42] = 1;
	fr[43] = 6;
	CHECK(wcn3990_observe(table, &count, fr, 44, 5, -54));
	CHECK(count == 1 && table[0].mhz == 2437 && table[0].cap == 1 && table[0].ie_len == 8);
	CHECK(wcn3990_matches(table, fr + 38, 3));
	CHECK(!wcn3990_matches(table, (const uint8_t *)"???", 3));
	CHECK(!wcn3990_matches(table, fr + 38, 2));
	memset(fr + 38, 0, 3);
	CHECK(!wcn3990_observe(table, &count, fr, 44, 6, -55));
	CHECK(table[0].ssid_len == 3);
	/* A full record beyond 512 bytes supplies new channel and name. */
	fr[0] = 0x80;
	fr[37] = 32;
	memset(fr + 38, 'A', 32);
	fr[70] = fr[327] = 221;
	fr[71] = fr[328] = 255;
	fr[584] = 48;
	fr[585] = 2;
	CHECK(wcn3990_observe(table, &count, fr, 588, 40, -50));
	CHECK(count == 1 && table[0].mhz == 5200 && table[0].ie_len == 552 && table[0].ie[548] == 48);
	CHECK(wcn3990_matches(table, fr + 38, 32));
	CHECK(!wcn3990_observe(table, &count, fr, 587, 40, -52));
	fr[37] = 33;
	CHECK(!wcn3990_observe(table, &count, fr, 71, 40, -52));
	CHECK(table[0].ie_len == 552 && wcn3990_matches(table, fr + 38, 32));
	CHECK(!wcn3990_observe(table, &count, fr, 35, 40, -52));
	CHECK(!wcn3990_observe(table, &count, fr, WP_BUF + 1, 40, -52));
	fr[37] = 32;
	for (unsigned k = 1; k <= WCN3990_BSS_MAX; k++) {
		fr[16] = (uint8_t)k;
		CHECK(wcn3990_observe(table, &count, fr, 70, 40, -48) == (k < WCN3990_BSS_MAX));
	}
	CHECK(count == WCN3990_BSS_MAX);
	return 0;
}

static int
fragments(void)
{
	uint8_t first[4096], tail[120], *p = first;
	uint32_t n = sizeof(first);
	memset(first, 0x1c, sizeof(first));
	memset(tail, 0xa7, sizeof(tail));
	CHECK(sm7125_fragment(9, 5, false, &p, &n, 120) == 0);
	p = tail;
	n = sizeof(tail);
	CHECK(sm7125_fragment(9, 6, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(8, 5, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(9, 5, true, &p, &n, 0) == 1);
	CHECK(n == 4216 && !memcmp(p, first, 4096) && !memcmp(p + 4096, tail, 120));
	p = first;
	n = sizeof(first);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, UINT32_MAX) < 0);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, 120) == 0);
	n = 119;
	CHECK(sm7125_fragment(1, 2, true, &p, &n, 0) < 0);
	n = 120;
	CHECK(sm7125_fragment(1, 2, true, &p, &n, 0) < 0);
	CHECK(sm7125_fragment(1, 2, false, &p, &n, 0) == 1);
	return 0;
}

static int
loader(void)
{
	uint8_t root[4096] = { 0 };
#define RADIO_ARGS "rd=md0 ufs=0 sm7125_radio=" RAM_NAME(RAM_RADIO_STAGE) " loader_return_after=300"
	CHECK(ram_reboot_word(&selected, selected.fb_base, RAM_WIDTH, RAM_HEIGHT, RAM_STRIDE));
	CHECK(ram_command("oem ramdisk", 0) && ram_command("oem ramdisk none", 0));
	CHECK(!ram_command("oem ramdisk", 1) && !ram_command("oem ramdisk none", 1));
	CHECK(!ram_command("oem ramdisk append", 0) && !ram_command("oem ramdisk patch 0", 0));
	CHECK(!ram_command("oem read boot 0 10", 0) && !ram_command("flash:boot", 0));
	CHECK(ram_radio_args(RADIO_ARGS));
	CHECK(!ram_radio_args("rd=md0 ufs=0 sm7125_radio=8 loader_return_after=300"));
	CHECK(ram_radio_args("rd=md0 ufs=0 sm7125_radio=9 loader_return_after=300") == (RAM_RADIO_STAGE == 9));
	CHECK(ram_radio_args("rd=md0 ufs=0 sm7125_radio=3 loader_return_after=300") == (RAM_RADIO_STAGE == 3));
	CHECK(!ram_radio_args(RADIO_ARGS "0"));
	CHECK(!ram_radio_args(RADIO_ARGS " lowdma=1"));
	CHECK(!ram_radio_args(RADIO_ARGS " ufs=0"));
	CHECK(!ram_radio_args(RADIO_ARGS " ufs=2"));
#undef RADIO_ARGS
	CHECK(!ram_radio_image(root, sizeof(root)));
	memcpy(root + 32, "NXSB", 4);
	root[37] = 16;
	root[40] = 1;
	CHECK(ram_radio_image(root, sizeof(root)));
	CHECK(!ram_radio_image(root, sizeof(root) - 1));
	CHECK(!ram_radio_image(root, RAM_RADIO_LIMIT + 4096));
	root[40] = 2;
	CHECK(!ram_radio_image(root, sizeof(root)));
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc == 1) {
		puts("fragments loader location combined snapshot scan socinfo lpass");
		return 0;
	}
	if (str_eq(argv[1], "lpass")) return lpass();
	if (str_eq(argv[1], "socinfo")) return socinfo();
	if (str_eq(argv[1], "scan")) return scan();
	if (str_eq(argv[1], "snapshot")) return snapshot();
	if (str_eq(argv[1], "combined")) return combined();
	if (str_eq(argv[1], "fragments")) return fragments();
	if (str_eq(argv[1], "loader")) return loader();
	if (!str_eq(argv[1], "location")) return 2;
	CHECK(sm7125_satellite_fix(true, 1, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(false, 1, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 0, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 4, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 0x11, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 0x21, 4, 0, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 4, 0x7ff8000000000000ULL, 0));
	CHECK(!sm7125_satellite_fix(true, 1, 4, 0, 0xc066800000000001ULL));
	return 0;
}
