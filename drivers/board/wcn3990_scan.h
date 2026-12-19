/* WCN3990 passive scan records, private to the station worker.
 * The console gets counts only. SSIDs are octets, never display strings. */
static const uint16_t wp_chans[] = {
	2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,
	5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320,
	5500, 5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680, 5700, 5720,     /* channels 100-144: DFS, passive only (home routers use them) */
	5745, 5765, 5785, 5805, 5825,
};
#define WP_NCHAN        ((unsigned)(sizeof(wp_chans) / sizeof(wp_chans[0])))

_Static_assert(WP_NCHAN <= 64, "channel visit mask");

struct wcn3990_visits {
	uint64_t mask;
	unsigned band24, band5;
};

static uint16_t
wcn3990_mhz(uint32_t channel)
{
	if (channel > 196) return channel <= UINT16_MAX ? (uint16_t)channel : 0;
	if (!channel) return 0;
	if (channel == 14) return 2484;
	return (uint16_t)((channel <= 13 ? 2407 : 5000) + 5 * channel);
}

/* Count only distinct requested frequencies from FOREIGN_CHANNEL events.
 * Repeated or unreported frequencies must not imply full coverage. */
static void
wcn3990_visit(struct wcn3990_visits *visits, uint32_t channel)
{
	uint16_t mhz = wcn3990_mhz(channel);
	for (unsigned i = 0; i < WP_NCHAN; ++i) {
		if (wp_chans[i] != mhz) continue;
		uint64_t bit = 1ull << i;
		if (!(visits->mask & bit)) {
			visits->mask |= bit;
			if (mhz < 2500) visits->band24++;
			else visits->band5++;
		}
		return;
	}
}

#define WCN3990_BSS_MAX 48
struct wcn3990_bss {
	uint8_t bssid[6];
	uint16_t mhz;
	int8_t rssi;
	uint8_t ssid_len;
	uint16_t ssid_offset, cap, bint, ie_len;
	uint8_t ie[WP_BUF]; /* a whole WMI buffer, including elements after the first 512 bytes */
};

static bool
wcn3990_matches(const struct wcn3990_bss *b, const uint8_t *name, size_t length)
{
	return length && length == b->ssid_len && !memcmp(b->ie + b->ssid_offset, name, length);
}

/* Install the complete information elements from a single beacon or probe
 * response. A subsequent visible report replaces the entire record, so
 * channel, name and capabilities cannot come from different frames. */
static bool
wcn3990_observe(struct wcn3990_bss *table, unsigned *count, const uint8_t *fr, size_t len,
    uint32_t channel, int8_t rssi)
{
	uint16_t rx = wcn3990_mhz(channel), mhz = rx;
	size_t name = 0, length = 0, end = 36;
	if (!rx || len < end || len > WP_BUF || (fr[0] != 0x80 && fr[0] != 0x50)) return false;
	while (end + 2 <= len) {
		uint8_t id = fr[end], n = fr[end + 1];
		if (end + 2 + n > len) break;
		if (id == 0) {
			if (name || n > 32) return false;
			name = end + 2;
			length = n;
		} else if (id == 3 && n == 1 && rx < 2500 && fr[end + 2] >= 1 && fr[end + 2] <= 13) {
			/* Adjacent 2.4 GHz channels overlap. DS reports the primary channel. */
			mhz = wcn3990_mhz(fr[end + 2]);
		}
		end += 2 + n;
	}
	if (!name) return false;
	/* Some hidden broadcasts pad the name with zeroes. */
	size_t i = 0;
	while (i < length && !fr[name + i]) ++i;
	if (i == length) length = 0;
	unsigned k = 0;
	while (k < *count && memcmp(table[k].bssid, fr + 16, 6)) ++k;
	if (k == *count) {
		if (k == WCN3990_BSS_MAX) return false;
		++*count;
	} else {
		/* A hidden beacon may follow a visible probe response. Never merge
		 * its IEs with the visible response, or replace a complete record
		 * with a truncated one. The table lasts just one scan. */
		if (end != len || (!length && table[k].ssid_len)) return false;
		if (mhz == table[k].mhz && rx != mhz) rssi = table[k].rssi;
	}
	struct wcn3990_bss *b = &table[k];
	memcpy(b->bssid, fr + 16, 6);
	b->mhz = mhz;
	b->rssi = rssi;
	b->bint = (uint16_t)(fr[32] | fr[33] << 8);
	b->cap = (uint16_t)(fr[34] | fr[35] << 8);
	b->ssid_offset = (uint16_t)(name - 36);
	b->ssid_len = (uint8_t)length;
	b->ie_len = (uint16_t)(end - 36);
	memcpy(b->ie, fr + 36, b->ie_len);
	return true;
}
