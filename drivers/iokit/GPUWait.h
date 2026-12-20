/* Poll the shared completion word promptly for short submissions. Each
 * poll also takes the queue lock and synchronizes a cache line. */
#ifndef HAKIOS_GPU_WAIT_H
#define HAKIOS_GPU_WAIT_H

static inline uint32_t
gpuPollIntervalUs(unsigned iteration, unsigned unchanged, bool adaptive)
{
	if (iteration < 8) return 50;
	if (iteration < 16) return 100;
	/* Leave the first frame at normal cadence. An advancing queue
	 * restores that cadence even when the target is still outstanding. */
	if (!adaptive || unchanged < 96) return 200;
	if (unchanged < 256) return 500;
	return 1000;
}

static inline uint64_t
gpuPollDelay(uint64_t interval, uint64_t elapsed, uint64_t budget)
{
	if (elapsed >= budget) return 0;
	return interval < budget - elapsed ? interval : budget - elapsed;
}

#endif
