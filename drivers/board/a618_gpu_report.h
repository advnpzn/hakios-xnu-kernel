/* Read-only result for the standalone A618 lab application, kern.a618_gpu.
 * The two images contain only verified RGBA8 data from the hardware. */
#ifndef A618_GPU_REPORT_H
#define A618_GPU_REPORT_H
#define A618_GPU_ABI 2u
struct a618_gpu_report {
	uint32_t version, request_mhz, frames, p50_us, p95_us, max_us, total_us, checked_pixels;
	uint32_t tile[32 * 16];
	uint32_t render_mode, rendered[64 * 64];
};
#endif
