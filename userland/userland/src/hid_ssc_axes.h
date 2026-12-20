/* Qualcomm SSC publishes device-frame samples from the configured sensor
 * hub. Direct-bus IMU mounting belongs in imu.c. The HID accelerometer
 * reports gravity in g with the opposite sign. Angular velocity in rad/s
 * and the magnetic field in microtesla keep their units and signs. */
#ifndef HAKIOS_HID_SSC_AXES_H
#define HAKIOS_HID_SSC_AXES_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline float
float_of(uint32_t bits)
{
	float f;

	memcpy(&f, &bits, sizeof(f));
	return f;
}

/*
 * The orientation from the acceleration (Apple's, in g): the axis gravity is most along, held until another is
 * clearly more so -- so that a phone tilted half way does not flap between two.
 */
static inline int
orientation_of(double x, double y, double z, int was)
{
	double ax = fabs(x), ay = fabs(y), az = fabs(z);

	if (az > 0.85) {
		return z < 0 ? 5 : 6;
	}
	if (ay > 0.55 && ay > 1.3 * ax) {
		return y < 0 ? 1 : 2;
	}
	if (ax > 0.55 && ax > 1.3 * ay) {
		return x < 0 ? 3 : 4;
	}
	return was;
}

static inline double
ssc_hid_axis(bool accelerometer, uint32_t bits)
{
	double value = float_of(bits);
	return accelerometer ? -value / 9.80665 : value;
}

#endif
