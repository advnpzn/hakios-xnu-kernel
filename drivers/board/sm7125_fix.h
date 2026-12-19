/* Additional filter on the shared QMI LOC parser's validated position.
 * IEEE-754 bit patterns of absolute values are ordered. Reject NaNs and
 * invalid angles without doing floating-point arithmetic in the kernel. */
static inline bool
sm7125_valid_angles(uint64_t lat, uint64_t lon)
{
	return (lat & 0x7fffffffffffffffULL) <= 0x4056800000000000ULL &&
	       (lon & 0x7fffffffffffffffULL) <= 0x4066800000000000ULL;
}

static inline bool
sm7125_satellite_fix(bool valid, uint32_t technology, unsigned satellites, uint64_t lat, uint64_t lon)
{
	return valid && satellites && (technology & 1u) && !(technology & (0x10u | 0x20u)) &&
	       sm7125_valid_angles(lat, lon);
}
