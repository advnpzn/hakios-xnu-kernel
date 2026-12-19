/* A single open tri_flat or tri_color render pass. The addresses match the A618
 * encoder's checked A618 layout. These buffers have no user mappings.
 * The target has a guard region on each side and the only other writable
 * allocation holds the render pass's completion words and clear state.
 */
#include "a618_draw_data.h"
#include "a618_color_data.h"

enum {
	A618_TGT = 0x20000000, A618_VS = 0x20010000, A618_FS = 0x20020000,
	A618_WORK = 0x20030000, A618_DRAW = 0x20034000, A618_COMMANDS = 0x20070000,
	A618_TARGET_SIZE = 64 * 64 * 4, A618_SETUP_AT = 0x2000,
};
static struct gpu_block a618_target, a618_vs, a618_fs, a618_work, a618_draw_ib, a618_commands;
static_assert(sizeof(a618_rgb_commands) == sizeof(a618_tri_commands));
static_assert(sizeof(a618_rgb_draw) == sizeof(a618_tri_draw));
static_assert(sizeof(a618_rgb_setup) == sizeof(a618_tri_setup));
static_assert(sizeof(a618_rgb_fs) == sizeof(a618_tri_fs));
static_assert(sizeof(a618_report.rendered) == A618_TARGET_SIZE);

static bool
a618_immutable(struct gpu_block *block, uint32_t address, uint32_t bytes, const uint32_t *words, uint32_t size)
{
	if (size > bytes || !block_new(&core_space, block, address, bytes, PTE_CORE | PTE_READ_ONLY)) {
		return false;
	}
	memcpy((void *)block->memory, words, size);
	to_memory(block->memory, bytes);
	return true;
}

static bool
a618_render_space(void)
{
	const bool rgb = a618_blit == 4;
	if ((!rgb && a618_blit != 3) || speed_bin != hakios_board()->gpu_pas.speed_bin || gpu_speed != 2 ||
	    !block_new(&core_space, &a618_target, A618_TGT - A618_TARGET_SIZE, 3 * A618_TARGET_SIZE, PTE_CORE) ||
	    !block_new(&core_space, &a618_work, A618_WORK, 0x4000, PTE_CORE) ||
	    !a618_immutable(&a618_vs, A618_VS, 0x4000, rgb ? a618_rgb_vs : a618_tri_vs,
	    rgb ? sizeof(a618_rgb_vs) : sizeof(a618_tri_vs)) ||
	    !a618_immutable(&a618_fs, A618_FS, 0x4000, rgb ? a618_rgb_fs : a618_tri_fs, sizeof(a618_tri_fs)) ||
	    !a618_immutable(&a618_draw_ib, A618_DRAW, A618_COMMANDS - A618_DRAW,
	    rgb ? a618_rgb_draw : a618_tri_draw, sizeof(a618_tri_draw)) ||
	    !a618_immutable(&a618_commands, A618_COMMANDS, 0x10000,
	    rgb ? a618_rgb_commands : a618_tri_commands, sizeof(a618_tri_commands))) {
		return false;
	}
	memset((void *)a618_target.memory, 0xa5, a618_target.size);
	to_memory(a618_target.memory, a618_target.size);
	static_assert(A618_SETUP_AT + sizeof(a618_tri_setup) <= 0x4000);
	memcpy((void *)(a618_work.memory + A618_SETUP_AT), rgb ? a618_rgb_setup : a618_tri_setup, sizeof(a618_tri_setup));
	to_memory(a618_work.memory, a618_work.size);
	return true;
}

/* Evaluate the vertex colours at pixel centres using units of 1/128.
 * In the upper half red is Y and green is X-Y. In the lower half
 * red is Y-X and green is X. Blue is one minus the greater coordinate. */
static unsigned
a618_rgb_error(uint32_t pixel, unsigned x, unsigned y, bool upper)
{
	if ((pixel >> 24) != 255) {
		return 255;
	}
	unsigned weights[3] = { upper ? 2 * y + 1 : 2 * (y - x),
	                       upper ? 2 * (x - y) : 2 * x + 1,
	                       127 - 2 * (upper ? x : y) };
	unsigned worst = 0;
	for (unsigned c = 0; c < 3; c++) {
		unsigned expected = (255 * weights[c] + 64) / 128;
		unsigned actual = (pixel >> (8 * c)) & 255;
		unsigned delta = expected > actual ? expected - actual : actual - expected;
		if (delta > worst) worst = delta;
	}
	return worst;
}

static bool
a618_render_verify(volatile const uint32_t *target, volatile const uint32_t *work, bool rgb)
{
	const uint32_t before = 0xa5a5a5a5, color = 0xff804020;
	const uint32_t *setup = rgb ? a618_rgb_setup : a618_tri_setup;
	volatile const uint32_t *pixels = target + A618_TARGET_SIZE / 4;
	uint32_t inside = 0, outside = 0, edge = 0, corrupt = 0, worst = 0, matched = 0;
	for (unsigned i = 0; i < 4096; i++) {
		uint32_t c = pixels[i];
		unsigned x = i % 64, y = i / 64;
		if (rgb) {
			unsigned deviation = a618_rgb_error(c, x, y, x > y);
			if (x == y) {
				unsigned other = a618_rgb_error(c, x, y, true);
				if (other < deviation) {
					deviation = other;
					edge++;
				}
			}
			if (deviation > worst) worst = deviation;
			matched += deviation <= 1;
		} else if (y > x) inside += c == color;
		else if (y < x) outside += c == before;
		else if (c == color) edge++;
		else if (c != before) corrupt++;
		corrupt += target[i] != before;
		corrupt += target[i + 8192] != before;
		uint32_t wanted = 0;
		if (i >= 2048 && i < 2048 + sizeof(a618_tri_setup) / 4) wanted = setup[i - 2048];
		if (i == 2048) wanted = 1;
		if (i == 2049) wanted = 2;
		if (i == 2066) wanted = 11;
		corrupt += work[i] != wanted;
	}
	if (rgb) {
		hakios_say("adreno: A618 color: %u of 4096 pixels, max deviation %u, upper diagonal %u errors %u completion %u/%u/%u\n",
		    matched, worst, edge, corrupt, work[2066], work[2048], work[2049]);
		return matched == 4096 && (edge == 0 || edge == 64) && !corrupt;
	}
	hakios_say("adreno: A618 triangle: interior %u exterior %u diagonal %u errors %u completion %u/%u/%u\n",
	    inside, outside, edge, corrupt, work[2066], work[2048], work[2049]);
	return inside == 2016 && outside == 2016 && (edge == 0 || edge == 64) && !corrupt;
}

static bool
a618_render_check(void)
{
	const bool rgb = a618_blit == 4;
	if (!core_runs || !zap_is_loaded || !a618_commands.memory || !a618_target.memory || !a618_work.memory ||
	    (rd(gpu.base + A618_CP_PROTECT_CNTL) & 0xb) != 0xb || !hakios_battery_qg_ready()) {
		return false;
	}
	ring_command(CP_EVENT_WRITE, 1);
	ring(EVENT_INVALIDATE_DEPTH);
	ring_command(CP_EVENT_WRITE, 1);
	ring(EVENT_INVALIDATE_COLOR);
	ring_command(CP_INDIRECT_BUFFER, 3);
	ring(A618_COMMANDS);
	ring(0);
	ring(sizeof(a618_tri_commands) / 4);
	ring_command(CP_WAIT_FOR_IDLE, 0);
	if (!ring_run(rgb ? "draw two interpolated triangles" : "draw the fixed 64x64 triangle") ||
	    (rd(gpu.base + RBBM_INT_0_STATUS) & A618_ERROR_BITS) || rd(gpu.base + CP_PROTECT_STATUS) != 0 ||
	    (rd(gpu.base + A618_CP_PROTECT_CNTL) & 0xb) != 0xb) {
		return false;
	}
	to_memory(a618_work.memory, a618_work.size);
	to_memory(a618_target.memory, a618_target.size);
	if (!a618_render_verify((volatile const uint32_t *)a618_target.memory, (volatile const uint32_t *)a618_work.memory, rgb) ||
	    !hakios_battery_qg_ready()) {
		return false;
	}
	memcpy(a618_report.rendered, (const void *)(a618_target.memory + A618_TARGET_SIZE), A618_TARGET_SIZE);
	a618_report.render_mode = a618_blit;
	return true;
}
