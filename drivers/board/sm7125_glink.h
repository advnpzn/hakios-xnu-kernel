/* One GLINK receive intent can arrive in multiple FIFO records. The original
 * SM7125 modem sends a 4,216-byte QRTR location packet as 4,096 + 120 bytes.
 * Reassemble by remote channel and local intent. No allocation in the poll loop. */
#define SM7125_PACKET_MAX 16384u
#define SM7125_FRAGMENT_SLOTS 4u
struct sm7125_partial {
	uint32_t channel, intent, total, used;
	uint8_t data[SM7125_PACKET_MAX];
};
static struct sm7125_partial sm7125_parts[SM7125_FRAGMENT_SLOTS];

/* 1 = ready, 0 = more records to come, -1 = inconsistent framing.
 * The consumer is synchronous and must finish before the next GLINK record. */
static int
sm7125_fragment(uint32_t channel, uint32_t intent, bool continuation,
    uint8_t **packet, uint32_t *length, uint32_t left)
{
	struct sm7125_partial *slot = NULL, *empty = NULL;
	uint32_t size = *length;
	for (unsigned i = 0; i < SM7125_FRAGMENT_SLOTS; i++) {
		struct sm7125_partial *p = &sm7125_parts[i];
		if (!p->used) {
			if (!empty) empty = p;
		} else if (p->channel == channel && p->intent == intent) {
			slot = p;
		}
	}
	if (!size || size > SM7125_PACKET_MAX || left > SM7125_PACKET_MAX - size) {
		if (slot) slot->used = 0;
		return -1;
	}
	if (!continuation) {
		if (slot) {
			slot->used = 0;
			return -1;
		}
		if (!left) return 1;
		if (!empty) return -1;
		slot = empty;
		slot->channel = channel;
		slot->intent = intent;
		slot->total = size + left;
	} else if (!slot || slot->total - slot->used != size + left) {
		if (slot) slot->used = 0;
		return -1;
	}
	memcpy(slot->data + slot->used, *packet, size);
	slot->used += size;
	if (left) return 0;
	*packet = slot->data;
	*length = slot->used;
	slot->used = 0;
	return 1;
}
