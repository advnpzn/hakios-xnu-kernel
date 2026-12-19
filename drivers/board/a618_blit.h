/* Bounded, off-screen A618 test. Fixed commands only. Nothing is supplied by
 * userspace. First draw in the middle of the existing scratch page, leaving a
 * KiB on both sides. Level 2 adds a private surface with a 4 KiB guard at each
 * end and 32 bytes of padding on every row. All addresses below are IOVAs.
 *
 * Reference: Mesa 25.0.7, freedreno/registers/adreno/{a6xx,adreno_pm4}.xml,
 * freedreno/vulkan/tu_clear_blit.cc (r2d), freedreno/common/freedreno_gpu_event.h
 * and gallium/drivers/freedreno/a6xx/fd6_screen.cc (one CCU, 64 KiB depth).
 */
#include "a618_gpu_report.h"
static struct a618_gpu_report a618_report;
#include "a618_render.h"
static int a618_gpu_ready;
SYSCTL_STRUCT(_kern, OID_AUTO, a618_gpu, CTLFLAG_RD | CTLFLAG_LOCKED, &a618_report,
    a618_gpu_report, "A618 fixed drawing tests, version and RGBA8 previews");
SYSCTL_INT(_kern, OID_AUTO, a618_gpu_ready, CTLFLAG_RD | CTLFLAG_LOCKED, &a618_gpu_ready, 0,
    "A618 graphics report ready, 0 pending, 1 passed, -1 failed");

enum {
	A618_TILE_AT = 1024, A618_WIDTH = 32, A618_HEIGHT = 16,
	A618_TILE_WORDS = A618_WIDTH * A618_HEIGHT,
	A618_PANEL_ADDRESS = 0x02000000, A618_PANEL_AT = 4096,
	A618_PANEL_WIDTH = 1080, A618_PANEL_HEIGHT = 2400, A618_PANEL_STRIDE = 1088,
	A618_PANEL_SIZE = 2 * A618_PANEL_AT + A618_PANEL_STRIDE * A618_PANEL_HEIGHT * 4,
	A618_FRAMES = 120,
	A618_CP_SET_MARKER = 0x65, A618_CP_BLIT = 0x2c,
	A618_RM_BLIT_2D = 12, A618_BLIT_SCALE = 3, A618_RGBA8 = 0x30,
	A618_GRAS_2D = 0x8400, A618_GRAS_TL = 0x8405, A618_GRAS_BR = 0x8406,
	A618_RB_2D = 0x8c00, A618_RB_PIXEL = 0x8c01, A618_RB_DST_INFO = 0x8c17,
	A618_RB_DST_LO = 0x8c18, A618_RB_DST_HI = 0x8c19, A618_RB_PITCH = 0x8c1a,
	A618_RB_COLOR = 0x8c2c, A618_RB_CCU = 0x8e07, A618_SP_FORMAT = 0xacc0,
	A618_CCU_FLUSH_COLOR = 0x1d, A618_COLOR_FENCE_AT = GPU_FENCE_AT + 16,
};

static struct gpu_block a618_panel;

static bool
a618_panel_space(void)
{
	return speed_bin == hakios_board()->gpu_pas.speed_bin && gpu_speed == 2 &&
	       block_new(&core_space, &a618_panel, A618_PANEL_ADDRESS, A618_PANEL_SIZE, PTE_CORE) &&
	       (a618_blit < 3 || a618_render_space());
}

static void
a618_color_fence(uint32_t event, uint32_t offset, uint32_t sequence)
{
	/* CP_EVENT_WRITE bit 30 selects a 64-bit hardware timestamp. Leave it
	 * clear for a 32-bit sequence value (as in tu_autotune.cc on A6xx). */
	ring_command(CP_EVENT_WRITE, 4);
	ring(event);
	ring(CORE_SCRATCH_ADDRESS + offset);
	ring(0);
	ring(sequence);
}

static const uint32_t a618_colors[4] = { 0xffd7c732, 0xff3c79fc, 0xfffb935a, 0xff465392 };

static void
a618_draw(bool panel, unsigned pass)
{
	/* RGBA8, WZYX (native order), linear, no blending or input texture. */
	const uint32_t solid = (0xfu << 20) | (A618_RGBA8 << 8) | (1u << 7);
	const uint32_t width = panel ? A618_PANEL_WIDTH : A618_WIDTH;
	const uint32_t height = panel ? A618_PANEL_HEIGHT : A618_HEIGHT;
	const uint32_t stride = panel ? A618_PANEL_STRIDE : A618_WIDTH;
	const uint32_t dest = panel ? A618_PANEL_ADDRESS + A618_PANEL_AT : CORE_SCRATCH_ADDRESS + A618_TILE_AT;

	ring_command(CP_WAIT_FOR_IDLE, 0);
	ring_command(CP_EVENT_WRITE, 1);
	ring(EVENT_INVALIDATE_DEPTH);
	ring_command(CP_EVENT_WRITE, 1);
	ring(EVENT_INVALIDATE_COLOR);
	ring_command(A618_CP_SET_MARKER, 1);
	ring(A618_RM_BLIT_2D);
	ring_register(A618_RB_CCU, (65536u >> 12) << 23);
	ring_register(A618_RB_PIXEL, 0);
	ring_register(A618_RB_2D, solid);
	ring_register(A618_GRAS_2D, solid);
	ring_register(A618_SP_FORMAT, (0xfu << 12) | (A618_RGBA8 << 3));
	ring_register(A618_RB_DST_INFO, A618_RGBA8);
	ring_register(A618_RB_DST_LO, dest);
	ring_register(A618_RB_DST_HI, 0);
	ring_register(A618_RB_PITCH, (stride * 4) >> 6);
	for (unsigned q = 0; q < 4; q++) {
		uint32_t x = (q & 1u) * (width / 2), y = (q >> 1) * (height / 2);
		for (unsigned c = 0; c < 4; c++) {
			ring_register(A618_RB_COLOR + c, (a618_colors[(q + pass) & 3] >> (c * 8)) & 255u);
		}
		ring_register(A618_GRAS_TL, (y << 16) | x);
		ring_register(A618_GRAS_BR, ((y + height / 2 - 1) << 16) | (x + width / 2 - 1));
		/* A618's blit_wfi_quirk: wait before each BLIT_OP_SCALE. */
		ring_command(CP_WAIT_FOR_IDLE, 0);
		ring_command(A618_CP_BLIT, 1);
		ring(A618_BLIT_SCALE);
	}
	a618_color_fence(A618_CCU_FLUSH_COLOR, A618_COLOR_FENCE_AT, 2 * pass + 1);
	a618_color_fence(EVENT_CACHE_FLUSH_TS, GPU_FENCE_AT, 2 * pass + 2);
	ring_command(CP_WAIT_FOR_IDLE, 0);
}

static bool
a618_tile_check(void)
{
	volatile uint32_t *page = (volatile uint32_t *)core_scratch.memory;
	const unsigned first = A618_TILE_AT / 4, fence = GPU_FENCE_AT / 4;
	uint32_t correct = 0, damaged = 0;
	const uint32_t marker = 0x5aa5ca5e;
	if (!core_runs || !zap_is_loaded || speed_bin != hakios_board()->gpu_pas.speed_bin || gpu_speed != 2 ||
	    core_scratch.size != 4096 || core_scratch.address != CORE_SCRATCH_ADDRESS ||
	    (rd(gpu.base + A618_CP_PROTECT_CNTL) & 0xb) != 0xb || !hakios_battery_qg_ready()) {
		return false;
	}
	for (unsigned i = 1; i < 1024; i++) {
		page[i] = marker ^ i;
	}
	to_memory(core_scratch.memory, 4096);
	a618_draw(false, 0);
	if (!ring_run("fill four RGBA8 rectangles") || (rd(gpu.base + RBBM_INT_0_STATUS) & A618_ERROR_BITS) ||
	    rd(gpu.base + CP_PROTECT_STATUS) != 0) {
		return false;
	}
	to_memory(core_scratch.memory, 4096);
	for (unsigned i = 1; i < 1024; i++) {
		if (i >= first && i < first + A618_TILE_WORDS) {
			unsigned x = (i - first) % A618_WIDTH, y = (i - first) / A618_WIDTH;
			correct += page[i] == a618_colors[(y >= 8 ? 2 : 0) + (x >= 16)];
		} else if (i != fence && i != A618_COLOR_FENCE_AT / 4 && page[i] != (marker ^ i)) {
			damaged++;
		}
	}
	hakios_say("adreno: A618 RGBA8: %u of 512 pixels, fence %u, %u guard errors, color fence %u, corners %#x %#x %#x %#x\n",
	    correct, page[fence], damaged, page[A618_COLOR_FENCE_AT / 4],
	    page[first], page[first + 31], page[first + 480], page[first + 511]);
	return page[0] == 0x600dc0de && correct == A618_TILE_WORDS && page[fence] == 2 &&
	       page[A618_COLOR_FENCE_AT / 4] == 1 && damaged == 0;
}

static bool
a618_full_check(void)
{
	volatile uint32_t *pixels = (volatile uint32_t *)a618_panel.memory;
	volatile uint32_t *page = (volatile uint32_t *)core_scratch.memory;
	const uint32_t pattern = 0xd17e4a82;
	uint32_t us[A618_FRAMES], correct = 0, damaged = 0, total = 0;
	if (!pixels || a618_panel.size != A618_PANEL_SIZE || a618_panel.address != A618_PANEL_ADDRESS) {
		return false;
	}
	for (unsigned i = 0; i < A618_PANEL_SIZE / 4; i++) {
		pixels[i] = pattern ^ i;
	}
	to_memory(a618_panel.memory, A618_PANEL_SIZE);
	hakios_say("adreno: A618 starting 120 offscreen 1080x2400 fills at a 4352-byte pitch\n");
	for (unsigned pass = 1; pass <= A618_FRAMES; pass++) {
		if (!hakios_battery_qg_ready()) {
			return false;
		}
		uint64_t start = mach_absolute_time(), ns;
		a618_draw(true, pass);
		if (!ring_submit_and_wait("fill a A618 panel-sized buffer", false)) {
			return false;
		}
		to_memory(core_scratch.memory + GPU_FENCE_AT, 64);
		if (page[GPU_FENCE_AT / 4] != 2 * pass + 2 || page[A618_COLOR_FENCE_AT / 4] != 2 * pass + 1 ||
		    (rd(gpu.base + RBBM_INT_0_STATUS) & A618_ERROR_BITS) || rd(gpu.base + CP_PROTECT_STATUS) != 0) {
			hakios_say("adreno: A618 2D completion failed on pass %u\n", pass);
			return false;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
		if (ns < 1000 || ns > 250000000ull) {
			return false;
		}
		/* Insertion sort, nearest-rank percentiles. Exclude initialization
		 * and the final full readback, include construction and polling. */
		unsigned at = pass - 1;
		uint32_t elapsed = (uint32_t)((ns + 500) / 1000);
		total += elapsed;
		while (at && us[at - 1] > elapsed) {
			us[at] = us[at - 1];
			at--;
		}
		us[at] = elapsed;
	}
	to_memory(a618_panel.memory, A618_PANEL_SIZE);
	for (unsigned i = 0; i < A618_PANEL_SIZE / 4; i++) {
		unsigned offset = i - A618_PANEL_AT / 4;
		unsigned x = offset % A618_PANEL_STRIDE, y = offset / A618_PANEL_STRIDE;
		if (i >= A618_PANEL_AT / 4 && y < A618_PANEL_HEIGHT && x < A618_PANEL_WIDTH) {
			unsigned q = (y >= A618_PANEL_HEIGHT / 2 ? 2 : 0) + (x >= A618_PANEL_WIDTH / 2);
			correct += pixels[i] == a618_colors[(q + A618_FRAMES) & 3];
		} else {
			damaged += pixels[i] != (pattern ^ i);
		}
	}
	hakios_say("adreno: A618 1080x2400: %u fills, %u us total, p50 %u us, p95 %u us, max %u us, "
	    "%u final pixels matched, %u guard errors\n", A618_FRAMES, total,
	    us[A618_FRAMES / 2 - 1], us[A618_FRAMES * 95 / 100 - 1], us[A618_FRAMES - 1], correct, damaged);
	if (correct != A618_PANEL_WIDTH * A618_PANEL_HEIGHT || damaged || !hakios_battery_qg_ready()) {
		return false;
	}
	a618_report.frames = A618_FRAMES;
	a618_report.p50_us = us[A618_FRAMES / 2 - 1];
	a618_report.p95_us = us[A618_FRAMES * 95 / 100 - 1];
	a618_report.max_us = us[A618_FRAMES - 1];
	a618_report.total_us = total;
	a618_report.checked_pixels = correct;
	return true;
}

static bool
a618_blit_check(void)
{
	if (!a618_tile_check() || (a618_blit >= 2 && !a618_full_check()) || (a618_blit >= 3 && !a618_render_check())) {
		a618_gpu_ready = -1;
		return false;
	}
	/* Copy just the verified tile, never the memory around it. */
	volatile uint32_t *page = (volatile uint32_t *)core_scratch.memory;
	to_memory(core_scratch.memory, 4096);
	for (unsigned i = 0; i < A618_TILE_WORDS; i++) {
		a618_report.tile[i] = page[A618_TILE_AT / 4 + i];
	}
	a618_report.request_mhz = 267;
	a618_report.version = A618_GPU_ABI;
	__atomic_store_n(&a618_gpu_ready, 1, __ATOMIC_RELEASE);
	return true;
}
