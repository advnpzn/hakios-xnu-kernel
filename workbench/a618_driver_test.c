/* The production A618 code against a narrow model of its CP packets.
 * No phone, SMC, iOS binaries or firmware. The model executes just the
 * RGBA8 fixed draw. It does not interpret shaders or claim a hardware run. */
#include <unistd.h>
#include "fakekernel.h"
#define static_assert(c) _Static_assert((c), #c)
#include "board/scm.h"

#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define STATE "a618_metal"
static bool gauge = true, published, offered, refuse, expire, dcvs_ack;
static unsigned stopped, scm_calls;

static int
reject_scm(uint64_t fn, uint64_t args, uint64_t first, uint64_t second, uint64_t third, uint64_t *answer)
{
	scm_calls++;
	*answer = ~0ull;
	return -1;
}

vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size) { return phys; }
vm_offset_t ml_io_map_wcomb(vm_offset_t phys, vm_size_t size) { return phys; }
uint64_t kvtophys(vm_offset_t va) { return va; }
int kmem_alloc(void *map, vm_offset_t *addr, vm_size_t size, int flags, int tag)
{
	return kmem_alloc_contig(map, addr, size, PAGE_MASK, 0, 0, flags, tag);
}
const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk)
{
	*size = 0;
	return NULL;
}
int sm7125_rpmh_crypto_vote(uint32_t vote) { return -1; }
int sm7125_rpmh_ddr_vote(uint32_t vote, bool send) { return -1; }
bool hakios_battery_qg_ready(void) { return gauge; }
uint32_t hakios_thermal_gpu_ceiling(void) { return 10; }
bool hakios_gpu_ready(void) { return published; }
void hakios_adreno_stop(void) { stopped++; published = false; }
bool MiniIOMobileFramebufferEnableA618(void) { offered = !refuse; return offered; }
void gic_v3_spi_mask(uint32_t intid) {}

#define CONFIG_ADRENO_A618_SYSTEM 1
#define CONFIG_IOKIT_GPU 1
#define HAKIOS_MMIO_TEST 1
#define KERNEL 1
#define hakios_scm_call reject_scm
#define SYSCTL_STRUCT(...)
#define get a618_get
#define set a618_set
#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "board/board.c"
#include "board/adreno_a618.c"
#undef get
#undef set

bool hakios_gpu_claim(const struct adreno_queue *queue) { return queue == &a618_queue; }
bool hakios_gpu_publish(const struct adreno_queue *queue)
{
	EXPECT(queue == &a618_queue && queue->healthy());
	EXPECT(queue->chip_id == 0x06010800 && queue->speed_bin == 159);
	EXPECT(queue->khz == (a618_dvfs == 1 ? 750000 : 267000));
	EXPECT(queue->cursor == ring_sent && queue->ring_words == 8192);
	EXPECT(queue->gmem_base == 0x100000 && queue->gmem_bytes == 512 * 1024 && queue->highest_bank_bit == 14);
	published = true;
	if (expire) EXPECT(try_as_root(STATE, 0) == 0);
	return true;
}

static uint32_t reg_space[0x10000], ring_mem[RING_WORDS], scratch[1024];
static uint32_t *reg(vm_offset_t addr)
{
	EXPECT((addr & 3) == 0 && addr / 4 < sizeof(reg_space) / sizeof(*reg_space));
	return reg_space + addr / 4;
}

static unsigned reads;
uint32_t hakios_test_rd(vm_offset_t addr) { reads++; return *reg(addr); }
static void process_ring(uint32_t end);
void hakios_test_wr(vm_offset_t addr, uint32_t n)
{
	*reg(addr) = n;
	if (addr == gmu.base + GMU_HOST2GMU_INTR_SET && dcvs_ack && n == (1u << OOB_DCVS))
		*reg(gmu.base + GMU_GMU2HOST_INTR_INFO) |= 1u << OOB_ANSWER(OOB_DCVS);
	if (addr == gmu.base + GMU_GMU2HOST_INTR_CLR) *reg(gmu.base + GMU_GMU2HOST_INTR_INFO) &= ~n;
	if (addr == gpu.base + CP_RB_WPTR) process_ring(n);
}

static void
setup(void)
{
	/* The public device fixtures don't include anyone's private GPU board.
	 * This CP model needs only the feature and the speed table selector. */
	static const struct hakios_board fixture = {
		.name = "test-a618", .features = HAKIOS_HAS_GPU_A618, .gpu_pas = { .speed_bin = 159 }
	};
	found = &fixture;
	looked = true;
	fake_pid = 1;
	fake_delay_divisor = 100;
	EXPECT(hakios_board_has(HAKIOS_HAS_GPU_A618));
	gpu.base = 0x1000;
	gpucc.base = 0x10000;
	gmu.base = 0x18000;
	smmu.base = 0x28000;
	gbif.base = 0x38000;
	smmu_page = 0x1000;
	smmu_pages = 8;
	core_scratch.memory = (vm_offset_t)scratch;
	core_scratch.size = sizeof(scratch);
	core_scratch.address = CORE_SCRATCH_ADDRESS;
	core_ring.memory = (vm_offset_t)ring_mem;
	core_runs = core_is_on = gmu_runs = gmu_space_is_on = core_space_is_on = zap_is_loaded = true;
	*reg(gpucc.base + GPUCC_GX_GDSCR) = GDSC_POWER_ON;
	*reg(gpu.base + A618_CP_PROTECT_CNTL) = 0xb;
	*reg(gbif.base + GBIF_HALT_ACK) = 3;
	speed_bin = hakios_board()->gpu_pas.speed_bin;
	a618_blit = 1;
	a618_system = true;
	a618_metal_state = 0;
	scratch[0] = 0x600dc0de;
}
/* The same destinations as the hardware, decoded from the command words.
 * This deliberately does not use the reference colours or expected pixels. */
static uint32_t regs[65536], blits, fences;
static bool corrupt, skip_fence, overrun;

static void
fill(void)
{
	uint32_t lo = regs[A618_GRAS_TL], hi = regs[A618_GRAS_BR], color = 0;
	uint32_t offset = regs[A618_RB_DST_LO] - CORE_SCRATCH_ADDRESS;
	uint32_t pitch = regs[A618_RB_PITCH] * 64;
	EXPECT(regs[A618_RB_DST_INFO] == A618_RGBA8 && !regs[A618_RB_DST_HI]);
	EXPECT(pitch == 128 && offset == 1024 && (hi >> 16) < 16 && (hi & 0xffff) < 32);
	for (unsigned c = 0; c < 4; c++) color |= (regs[A618_RB_COLOR + c] & 255) << (8 * c);
	for (unsigned y = lo >> 16; y <= hi >> 16; ++y) {
		for (unsigned x = lo & 0xffff; x <= (hi & 0xffff); ++x) {
			scratch[(offset + y * pitch) / 4 + x] = color;
		}
	}
	blits++;
}

static void
process_ring(uint32_t end)
{
	uint32_t *read = reg(gpu.base + CP_RB_RPTR);
	bool waited = false;
	/* The tile starts on a fresh ring. The shared queue test covers wraparound. */
	EXPECT(*read <= end && end < RING_WORDS);
	while (*read < end) {
		uint32_t header = ring_mem[(*read)++], type = header >> 28;
		if (type == 4) {
			uint32_t dest = header >> 8 & 0x7ffff;
			EXPECT(dest < 65536 && (header & 0x7f) == 1 && *read < end);
			EXPECT(__builtin_parity(header & 255) && __builtin_parity(header >> 8 & 0xfffff));
			regs[dest] = ring_mem[(*read)++];
			waited = false;
			continue;
		}
		uint32_t op = header >> 16 & 0x7f, n = header & 0x3fff;
		uint32_t *args = ring_mem + *read;
		EXPECT(type == 7 && n <= end - *read);
		EXPECT(__builtin_parity(header & 0xffff) && __builtin_parity(header >> 16 & 255));
		if (op == CP_WAIT_FOR_IDLE) {
			EXPECT(!n);
		} else if (op == A618_CP_SET_MARKER) {
			EXPECT(n == 1 && args[0] == A618_RM_BLIT_2D);
		} else if (op == A618_CP_BLIT) {
			EXPECT(n == 1 && args[0] == A618_BLIT_SCALE && waited);
			fill();
		} else if (op == CP_EVENT_WRITE && n == 4) {
			uint32_t offset = args[1] - CORE_SCRATCH_ADDRESS;
			EXPECT(!args[2] && (offset == GPU_FENCE_AT || offset == A618_COLOR_FENCE_AT));
			EXPECT(args[0] == (offset == GPU_FENCE_AT ? EVENT_CACHE_FLUSH_TS : A618_CCU_FLUSH_COLOR));
			if (!skip_fence || offset != GPU_FENCE_AT) scratch[offset / 4] = args[3];
			fences++;
		} else {
			EXPECT(op == CP_EVENT_WRITE && n == 1 &&
			    (args[0] == EVENT_INVALIDATE_DEPTH || args[0] == EVENT_INVALIDATE_COLOR));
		}
		*read += n;
		waited = op == CP_WAIT_FOR_IDLE;
	}
	if (corrupt) scratch[256] ^= 1;
	if (overrun) scratch[768] ^= 1;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		puts("tile pixel guard fence faults activate denied timeout during_fence after_fence registry quiesce dvfs clocks slow");
		return 0;
	}
#define CASE(s) (!strcmp(argv[1], (s)))
	setup();
	EXPECT(a618_healthy() && get(STATE) == 0 && !a618_publish());
	corrupt = CASE("pixel");
	skip_fence = CASE("fence");
	overrun = CASE("guard");
	if (corrupt || skip_fence || overrun) {
		EXPECT(!a618_blit_check() && a618_gpu_ready == -1 && !a618_publish());
	} else {
		EXPECT(a618_blit_check() && a618_gpu_ready == 1);
		EXPECT(blits == 4 && fences == 2 && a618_report.request_mhz == 267);
		if (CASE("slow")) {
			struct a618_head head = {}, report = {};
			uint32_t *retired = scratch + GPU_FENCE_AT / 4;
			uint32_t *cp = reg(gpu.base + A618_CP_CYCLES), *busy = reg(gpu.base + A618_RBBM_CYCLES);
			uint32_t *xo = reg(gmu.base + GMU_ALWAYS_ON_COUNTER_L);
			*reg(gpu.base + A618_RBBM_SELECT) = A618_MASKED_BUSY;
			*reg(gpu.base + RBBM_STATUS) = RBBM_STATUS_BUSY;
			a618_metal_state = 2;
			a618_clock_row = gpu_speed;
			*retired = 17;
			a618_submitted(21, 0);
			unsigned before = reads;
			EXPECT(!a618_slow_head(&head, 17, 18, 1, &report) && !head.fence); /* off */
			a618_clock_check = 1;
			EXPECT(!a618_slow_head(&head, 17, 18, 100, &report));
			EXPECT(!a618_slow_head(&head, 17, 19, 100099, &report) && !head.attempts);
			EXPECT(reads == before);
			*cp = *busy = *xo = UINT32_MAX - 100;
			EXPECT(!a618_slow_head(&head, 17, 20, 100100, &report) && head.attempts == 1);
			*cp += 6000000; *busy += 6000000; *xo += 153600;
			a618_clock_epoch++;
			EXPECT(!a618_slow_head(&head, 17, 21, 108100, &report) && !head.khz);
			*cp += 6000000; *busy += 6000000; *xo += 153600;
			EXPECT(!a618_slow_head(&head, 17, 21, 116100, &report) && head.khz == 750000);
			EXPECT(!a618_slow_head(&head, 17, 21, 3000100, &report) && head.attempts == 3);
			/* The three buffers waiting behind a long head aren't charged its time. */
			*retired = 18;
			EXPECT(a618_slow_head(&head, 18, 21, 3008100, &report));
			EXPECT(report.fence == 18 && report.behind == 3 && report.last_us - report.first_us == 3000000);
			EXPECT(report.requested == 267000 && report.khz == 750000 && report.ticks == 153600);
			EXPECT(head.fence == 19 && !head.khz && !head.attempts);
			*retired = 21;
			EXPECT(!a618_slow_head(&head, 21, 21, 3016100, &report) && !head.fence);
			/* A transition between reading the head and sampling, then quiesce.
			 * Never carry a window across the change or report the vote as a reading. */
			a618_submitted(24, 0);
			EXPECT(!a618_slow_head(&head, 21, 24, 3020000, &report));
			*retired = 22;
			EXPECT(!a618_slow_head(&head, 21, 24, 3120000, &report) && !head.previous.fence);
			a618_quiesce();
			before = reads;
			for (int i = 1; i <= 10; i++)
				EXPECT(!a618_slow_head(&head, 21, 24, 3120000 + 8000 * i, &report));
			EXPECT(a618_slow_head(&head, 24, 24, 3220000, &report));
			EXPECT(reads == before);
			EXPECT(report.attempts == 8 && !report.khz && !report.requested && !report.ticks);
		} else if (CASE("clocks")) {
			struct a618_sample a, b;
			uint32_t idle = 0;
			uint32_t *retired = scratch + GPU_FENCE_AT / 4;
			uint32_t *cp = reg(gpu.base + A618_CP_CYCLES), *busy = reg(gpu.base + A618_RBBM_CYCLES);
			uint32_t *xo = reg(gmu.base + GMU_ALWAYS_ON_COUNTER_L);
			*reg(gpu.base + A618_RBBM_SELECT) = A618_MASKED_BUSY;
			*reg(gpu.base + RBBM_STATUS) = RBBM_STATUS_BUSY;
			*retired = 17;
			a618_submitted(18, 0);
			a618_clock_row = gpu_speed;
			EXPECT(!a618_snapshot(&a, &idle));
			a618_metal_state = 2;
			*cp = *busy = *xo = UINT32_MAX - 100;
			EXPECT(a618_snapshot(&a, &idle) && a.fence == 18);
			*cp += 750000; *busy += 747000; *xo += 19200;
			EXPECT(a618_snapshot(&b, &idle) && a618_busy_window(&a, &b));
			/* Measured cycles, independent of the requested 267 MHz. */
			EXPECT(a618_clock_khz(b.cycles - a.cycles, b.xo - a.xo) == 750000);
			EXPECT(a618_clock_khz(2136000, 153600) == 267000 && !a618_clock_khz(1, 0));
			struct a618_sample bad = b;
			bad.busy -= 100000;
			EXPECT(!a618_busy_window(&a, &bad));
			bad = b; bad.busy += 100000;
			EXPECT(!a618_busy_window(&a, &bad));
			bad = b; bad.epoch++;
			EXPECT(!a618_busy_window(&a, &bad));
			bad = b; bad.fence++;
			EXPECT(!a618_busy_window(&a, &bad));
			bad = b; bad.xo--;
			EXPECT(!a618_busy_window(&a, &bad));
			bad = b; bad.xo += 12 * 19200;
			EXPECT(!a618_busy_window(&a, &bad));
			*reg(gpu.base + A618_RBBM_SELECT) = 0;
			EXPECT(!a618_snapshot(&b, &idle));
			*reg(gpu.base + A618_RBBM_SELECT) = A618_MASKED_BUSY;
			*reg(gpu.base + RBBM_STATUS) = 0;
			EXPECT(!a618_snapshot(&b, &idle));
			*reg(gpu.base + RBBM_STATUS) = RBBM_STATUS_BUSY;
			*retired = 18;
			EXPECT(!a618_snapshot(&b, &idle) && idle == 18);
			*retired = 17;
			a618_quiesce();
			EXPECT(!a618_snapshot(&b, &idle));
		} else if (CASE("dvfs")) {
			a618_dvfs = 1;
			gpu_top = atoll_speeds_for(speed_bin);
			EXPECT(gpu_top == 7 && a618_publish() && published);
			struct a618_load load = { .row = gpu_speed };
			EXPECT(a618_target_row(&load, 10000, false, 0, 10) == gpu_speed);
			EXPECT(a618_target_row(&load, 20000, false, 48000, 10) == gpu_speed + 1);
			EXPECT(a618_target_row(&load, 30000, false, 144000, 10) == gpu_top);
			load.row = gpu_top;
			EXPECT(a618_target_row(&load, 40000, false, 144000, 10) == gpu_top);
			EXPECT(a618_target_row(&load, 50000, false, 144000, 5) == 4);
			EXPECT(a618_target_row(&load, 80000, false, 144000, 10) == gpu_speed);
			EXPECT(a618_target_row(&load, 90000, true, 144000, 10) == gpu_top);
			EXPECT(a618_target_row(&load, 100000, true, 144000, 0) == gpu_speed);
			EXPECT(!a618_request_speed(gpu_top));
			gmu_talks = dcvs_ack = true;
			EXPECT(!a618_request_speed(gpu_speed - 1) && !a618_request_speed(gpu_top + 1));
			EXPECT(a618_request_speed(gpu_top));
			EXPECT(*reg(gmu.base + GMU_DCVS_PERF_SETTING) == (3u << 28 | gpu_top));
			EXPECT(*reg(gmu.base + GMU_DCVS_BW_SETTING) == 0xff);
			EXPECT(*reg(gmu.base + GMU_GMU2HOST_INTR_INFO) == 0);
			*reg(gmu.base + GMU_DCVS_RETURN) = 1;
			EXPECT(!a618_request_speed(gpu_speed));
			*reg(gmu.base + GMU_DCVS_RETURN) = 0;
			dcvs_ack = false;
			*reg(gmu.base + GMU_GMU2HOST_INTR_INFO) = 1u << OOB_ANSWER(OOB_DCVS);
			EXPECT(!a618_request_speed(gpu_top)); /* stale acknowledgement */
			*reg(gmu.base + GMU_GMU2HOST_INTR_INFO) = 0;
			EXPECT(!a618_request_speed(gpu_top)); /* timeout */
			a618_quiesce();
			EXPECT(!a618_request_speed(gpu_top) && !a618_measured_mhz());
		} else if (CASE("tile")) {
			EXPECT(!published && !offered);
		} else if (CASE("faults")) {
			struct { vm_offset_t addr; uint32_t value; } faults[] = {
				{ gpu.base + CP_PROTECT_STATUS, 1 }, { gpu.base + CP_HW_FAULT, 1 },
				{ gpu.base + A618_INT_0_STATUS, 1u << 23 },
				{ smmu.base + smmu_context(&core_space) + SMMU_CB_FSR, 2 },
				{ smmu.base + smmu_context(&gmu_space) + SMMU_CB_FSR, 2 },
				{ gmu.base + GMU_SPTPRAC_PWR_CLK_STATUS, 0xc0 },
			};
			for (unsigned i = 0; i < sizeof(faults) / sizeof(*faults); ++i) {
				*reg(faults[i].addr) = faults[i].value;
				EXPECT(!a618_publish() && !published);
				*reg(faults[i].addr) = 0;
			}
			gauge = false;
			EXPECT(!a618_publish());
			gauge = true;
			zap_is_loaded = false;
			EXPECT(!a618_publish());
		} else if (CASE("quiesce")) {
			a618_quiesce();
			EXPECT(!a618_powered() && !core_space_is_on && !gmu_space_is_on);
			EXPECT(*reg(smmu.base + SMMU_S2CR(core_match)) == SMMU_S2CR_FAULT);
			EXPECT(*reg(smmu.base + SMMU_S2CR(gmu_match)) == SMMU_S2CR_FAULT);
		} else if (CASE("timeout")) {
			EXPECT(!try_as_root(STATE, 0) && !a618_publish() && !published && !stopped);
		} else {
			expire = CASE("during_fence");
			EXPECT(a618_publish());
			if (expire) {
				EXPECT(!published && stopped == 1 && get(STATE) == UINT32_MAX);
			} else if (CASE("after_fence")) {
				EXPECT(!try_as_root(STATE, 0) && !published && stopped == 1);
				EXPECT(!try_as_root(STATE, 0) && stopped == 1);
			} else if (CASE("denied")) {
				fake_pid = 42;
				EXPECT(try_as_root(STATE, 1) == EPERM && try_as_root(STATE, 0) == EPERM);
				EXPECT(!offered && get(STATE) == 1);
			} else if (CASE("registry")) {
				refuse = true;
				EXPECT(try_as_root(STATE, 1) == ENXIO && !offered && stopped == 1);
			} else {
				EXPECT(CASE("activate") && get(STATE) == 1 && !offered);
				EXPECT(try_as_root(STATE, 2) == ENXIO);
				EXPECT(!try_as_root(STATE, 1) && offered && get(STATE) == 2);
				EXPECT(try_as_root(STATE, 1) == ENXIO && try_as_root(STATE, 0) == EBUSY);
			}
		}
	}
	EXPECT(!scm_calls);
	return 0;
}
