/* Synthetic QRTR indications into the real SSC parser and the same axis
 * conversion as backboardd. No DSP, firmware, calibration or phone. */
#include "fakekernel.h"
#include "../userland/userland/src/hid_ssc_axes.h"
#define KERNEL 1
#pragma GCC diagnostic ignored "-Wformat"
#include "board/ssc.c"

void hakios_als_report(uint32_t lux __unused, const char *name __unused) {}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); return 1; } } while (0)

/* The hub has assigned each virtual sensor a different id. Supply both
 * protobuf encodings used for an array of three fixed32 float values. */
static void
deliver(unsigned s, const float xyz[3], bool packed)
{
	uint8_t id[24], body[24], event[48], frame[128] = { 4, 1, 0, SSC_REPORT_SMALL, 0, 0, 0, 2 };
	struct pb pid = { id, sizeof(id), 0, false }, sample = { body, sizeof(body), 0, false };
	struct pb msg = { event, sizeof(event), 0, false }, report = { frame + 12, sizeof(frame) - 12, 0, false };
	uint32_t bits[3];
	memcpy(bits, xyz, sizeof(bits));
	ssc.sensor[s].found = true;
	ssc.sensor[s].low = s + 1;
	ssc.sensor[s].high = 42;
	pb_fixed(&pid, 1, s + 1, 8);
	pb_fixed(&pid, 2, 42, 8);
	if (packed) {
		pb_bytes(&sample, 1, bits, sizeof(bits));
	} else {
		for (unsigned i = 0; i < 3; ++i) pb_fixed(&sample, 1, bits[i], 4);
	}
	pb_tag(&sample, 2, 0);
	pb_varint(&sample, 3);
	pb_fixed(&msg, 1, EVENT_SAMPLE, 4);
	pb_fixed(&msg, 2, 1234, 8);
	pb_bytes(&msg, 3, body, sample.length);
	pb_bytes(&report, 1, id, pid.length);
	pb_bytes(&report, 2, event, msg.length);
	frame[5] = report.length + 5;
	frame[8] = report.length + 2;
	frame[10] = report.length;
	ssc_receive(NULL, 1, 1, frame, report.length + 12);
}

static int
axes(void)
{
	static const float g = 9.80665f;
	const float poses[][3] = { {0, g, 0}, {0, -g, 0}, {g, 0, 0}, {-g, 0, 0}, {0, 0, g}, {0, 0, -g} };
	for (unsigned i = 0; i < 6; ++i) {
		deliver(HAKIOS_MOTION_ACCEL, poses[i], i % 2);
		CHECK(ssc.ring.count[0] == i + 1 && ssc.motion.sample[0].hub_time == 1234);
		CHECK(!memcmp(ssc.ring.sample[0][i].v, poses[i], sizeof(poses[i])));
		CHECK(ssc.ring.sample[0][i].accuracy == 3);
		double a[3];
		for (unsigned j = 0; j < 3; ++j) a[j] = ssc_hid_axis(true, ssc.ring.sample[0][i].v[j]);
		CHECK(fabs(a[0]*a[0] + a[1]*a[1] + a[2]*a[2] - 1) < 1e-6);
		CHECK(orientation_of(a[0], a[1], a[2], 0) == (int)i + 1);
	}
	for (unsigned s = HAKIOS_MOTION_GYRO; s <= HAKIOS_MOTION_MAG; ++s) {
		for (unsigned i = 0; i <= HAKIOS_MOTION_RING; ++i) {
			const float vector[] = { (float)i + 1, -2.5f, 0.125f };
			deliver(s, vector, i % 2);
			CHECK(ssc.ring.count[s] == i + 1 && ssc.motion.sample[s].count == i + 1);
			for (unsigned j = 0; j < 3; ++j) {
				uint32_t bits = ssc.ring.sample[s][i % HAKIOS_MOTION_RING].v[j];
				CHECK(ssc_hid_axis(false, bits) == vector[j] && bits == ssc.motion.sample[s].v[j]);
			}
		}
	}
	CHECK(!ssc.bad);
	return 0;
}

static int
invalid(void)
{
	const float valid[] = { 1, 2, 3 };
	deliver(HAKIOS_MOTION_ACCEL, valid, true);
	const float broken[][3] = { {NAN, 1, 2}, {1, -INFINITY, 2}, {1, 2, INFINITY} };
	for (unsigned i = 0; i < 3; i++) deliver(HAKIOS_MOTION_ACCEL, broken[i], i % 2);
	uint8_t partial[15] = { 10, 13 }; /* packed block ends partway through a float */
	sample_event(HAKIOS_MOTION_ACCEL, 0, partial, sizeof(partial));
	partial[1] = 12;
	partial[14] = 16; /* a complete vector followed by a missing accuracy value */
	sample_event(HAKIOS_MOTION_ACCEL, 0, partial, sizeof(partial));
	CHECK(ssc.bad == 5 && ssc.ring.count[0] == 1 && ssc.motion.sample[0].count == 1);
	CHECK(!memcmp(ssc.motion.sample[0].v, valid, sizeof(valid)));
	CHECK(milli(0x00800000) == 0 && milli(0x88000000) == 0 && milli(0x3a900000) == 1);
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc == 1) {
		puts("axes invalid");
		return 0;
	}
	if (!strcmp(argv[1], "axes")) return axes();
	if (!strcmp(argv[1], "invalid")) return invalid();
	return 2;
}
