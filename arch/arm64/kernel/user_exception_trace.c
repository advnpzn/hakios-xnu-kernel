/*
 * Bring-up aid: with boot-arg systrace set, describe every fatal-looking
 * exception a user thread takes, before it is delivered. There is no crash
 * reporter in this system, so this is the only place a crash is recorded.
 *
 * Besides the registers it prints the shared cache slide (most crashes are
 * inside system libraries: subtract the slide and look the address up in
 * the cache with "ipsw dyld a2s"), any text a register points at (the
 * library crash helpers leave their message in one) and the return
 * addresses found by walking the frame pointers.
 */

#include <arm/thread.h>
#include <kern/clock.h>
#include <kern/debug.h>
#include <kern/locks.h>
#include <kern/misc_protos.h>
#include <kern/startup.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/exception_types.h>
#include <mach/machine/thread_status.h>
#include <string.h>
#include <vm/vm_map.h>
#include <vm/vm_map_xnu.h>          /* xnu-12377 split the kernel-internal VM API into *_xnu.h */
#include <vm/vm_shared_region.h>
#include <vm/vm_shared_region_xnu.h>

extern char *proc_name_address(struct proc *p);
extern int proc_pid(struct proc *p);    /* (bsd/sys/proc.h; osfmk sees it only through headers a DEVELOPMENT kernel includes) */

void user_exception_trace(exception_type_t exception, mach_exception_data_t code, mach_msg_type_number_t count, thread_t thread);

static TUNABLE(uint32_t, user_exception_trace_enabled, "systrace", 0);

static bool
plausible_user_address(uint64_t address)
{
	return address >= 0x100000000ULL && address < MACH_VM_MAX_ADDRESS;
}

/*
 * Any program can take exceptions as fast as it likes (a handler that returns from SIGSEGV or SIGTRAP) or call
 * abort() with SIGABRT ignored, in a loop, and each report is lines on a console that may be a serial port: so many
 * reports in ten seconds and no more. The first one of the next ten seconds says how many were left out.
 */
#define USER_TRACE_BURST        10
#define USER_TRACE_WINDOW_NS    (10 * NSEC_PER_SEC)

static LCK_GRP_DECLARE(user_trace_group, "user_exception_trace");
static LCK_SPIN_DECLARE(user_trace_lock, &user_trace_group);

static bool
user_trace_allowed(void)
{
	static uint64_t window_start;
	static uint32_t taken, left_out;
	uint64_t now = mach_absolute_time(), elapsed_ns;
	uint32_t told = 0;
	bool allowed;

	lck_spin_lock(&user_trace_lock);
	absolutetime_to_nanoseconds(now - window_start, &elapsed_ns);
	if (window_start == 0 || elapsed_ns >= USER_TRACE_WINDOW_NS) {
		window_start = now;
		taken = 0;
		told = left_out;
		left_out = 0;
	}
	allowed = taken < USER_TRACE_BURST;
	if (allowed) {
		taken++;
	} else {
		left_out++;
	}
	lck_spin_unlock(&user_trace_lock);
	if (told != 0) {
		printf("usertrap: %u more exceptions and aborts were not described (at most %u in %llu seconds)\n", told,
		    USER_TRACE_BURST, (unsigned long long)(USER_TRACE_WINDOW_NS / NSEC_PER_SEC));
	}
	return allowed;
}

void
user_exception_trace(exception_type_t exception, mach_exception_data_t code, mach_msg_type_number_t count, thread_t thread)
{
	static const unsigned message_registers[] = { 0, 1, 2, 3, 8, 16 };
	const arm_saved_state_t *state;
	vm_shared_region_t region;
	uint64_t frame[2], fp;
	uint32_t slide = 0;
	task_t task;
	struct proc *proc;

	if (!user_exception_trace_enabled || thread != current_thread()) {
		return;
	}
	if (exception != EXC_BAD_ACCESS && exception != EXC_BAD_INSTRUCTION && exception != EXC_ARITHMETIC &&
	    exception != EXC_BREAKPOINT) {
		return;
	}
	task = get_threadtask(thread);
	state = get_user_regs(thread);
	if (task == kernel_task || state == NULL || !is_saved_state64(state) || !user_trace_allowed()) {
		return;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	proc = get_bsdtask_info(task);

	printf("usertrap: %s[%d] exception %d code 0x%llx 0x%llx: pc 0x%llx lr 0x%llx sp 0x%llx, shared cache slide 0x%x\n",
	    proc ? proc_name_address(proc) : "?", proc ? proc_pid(proc) : -1, exception,
	    count > 0 ? (unsigned long long)code[0] : 0, count > 1 ? (unsigned long long)code[1] : 0,
	    (unsigned long long)get_saved_state_pc(state), (unsigned long long)get_saved_state_lr(state),
	    (unsigned long long)get_saved_state_sp(state), slide);

	for (unsigned i = 0; i < sizeof(message_registers) / sizeof(message_registers[0]); i++) {
		uint64_t value = (uint64_t)get_saved_state_reg(state, message_registers[i]);
		char text[128];
		vm_size_t length = 0;
		bool printable = true;

		if (!plausible_user_address(value)) {
			continue;
		}
		bzero(text, sizeof(text));
		(void)copyinstr((user_addr_t)value, text, sizeof(text) - 1, &length);
		for (unsigned c = 0; c < 6; c++) {
			printable = printable && text[c] >= 0x20 && text[c] < 0x7f;
		}
		/*
		 * ... and of the rest only what comes before the first character that is not: a newline or an escape
		 * sequence of the program's would be the console's (a line of its own that looks like the kernel's)
		 */
		for (unsigned c = 6; c < sizeof(text); c++) {
			if (text[c] < 0x20 || text[c] >= 0x7f) {
				text[c] = 0;
				break;
			}
		}
		if (printable) {
			printf("usertrap:   x%u -> \"%s\"\n", message_registers[i], text);
		}
	}

	fp = (uint64_t)get_saved_state_fp(state);
	for (int depth = 0; depth < 10 && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
		if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
			break;
		}
		printf("usertrap:   called from 0x%llx\n", (unsigned long long)frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
}

/*
 * A program calls abort(): say which, and from where. The reason is usually an exception nobody
 * caught, or an assertion; the text of it goes to the program's standard error (boot-arg applog=1
 * puts that on the console), the stack is here.
 */
void user_abort_trace(void);

void
user_abort_trace(void)
{
	thread_t thread = current_thread();
	task_t task = get_threadtask(thread);
	const arm_saved_state_t *state = get_user_regs(thread);
	struct proc *proc = get_bsdtask_info(task);
	vm_shared_region_t region;
	uint64_t frame[2], fp;
	uint32_t slide = 0;

	if (task == kernel_task || state == NULL || !is_saved_state64(state) || !user_trace_allowed()) {
		return;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	printf("userabort: %s[%d] aborts, shared cache slide 0x%x; called from:", proc ? proc_name_address(proc) : "?",
	    proc ? proc_pid(proc) : -1, slide);
	fp = (uint64_t)get_saved_state_fp(state);
	for (int depth = 0; depth < 24 && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
		if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
			break;
		}
		printf(" 0x%llx", (unsigned long long)frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
	printf("\n");
}

/*
 * Boot-args ustacks=NAME[,NAME...] ustacks_at=SECONDS [ustacks_ms=MILLISECONDS]: that long after boot
 * (and then periodically) print where every thread of the named processes is -- pc, lr
 * and the return addresses up the stack. Shows what a daemon that "does nothing" waits for.
 * ustacks_now(NAME) does it at once: under QEMU, "qemu/touch.py stacks NAME" on the host.
 * The addresses are symbolized on the host (qemu/symstack.py).
 * The name "top" asks for something else: who has had the processor (see ustacks_top()).
 */
#include <ipc/ipc_port.h>
#include <kern/spl.h>
#include <kern/recount.h>
#include <kern/processor.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <kern/queue.h>
#include <pexpert/pexpert.h>

extern queue_head_t tasks;
extern lck_mtx_t tasks_threads_lock;

#define USTACKS_MAX_THREADS 96
#define USTACKS_MAX_FRAMES  14

static char ustacks_name[32];
static bool ustacks_selected(const char *name);
static uint32_t ustacks_every;
static uint32_t ustacks_threads = USTACKS_MAX_THREADS;  /* boot-arg ustacks_threads=N: only the first N (1: the main thread) */
/*
 * Boot-arg ustacks_tname=TEXT: only the threads whose name has TEXT in it (ustacks_tname=coreanimation:
 * the window server's render-server and its other threads), each line with the thread's name and, in
 * the first, the time in microseconds of mach_absolute_time (as the "tl:" lines of tools/latency.py);
 * the lines are few enough then to go to the loader's log as well, where all of a long run is kept.
 * ustacks_tname=* takes every thread, named or not, and sends them to the loader's log too.
 */
static char ustacks_tname[32];
static uint32_t ustacks_count;          /* boot-arg ustacks_count=N: so many times, then no more (0: for ever) */
static thread_call_t ustacks_call;

extern void bsd_getthreadname(void *uth, char *buffer);
extern void loader_log_line(const char *line);

/* Boot-arg sb_ipc=1 traces slow SpringBoard Mach waits, sb_ipc=2 also samples Setup.
 * Mode 3 adds backboardd and a bounded second pass over its workers when
 * it owns the sampled destination. Nothing runs on the message path. */
static TUNABLE(uint32_t, sb_ipc_enabled, "sb_ipc", 0);
struct sb_ipc_sample {
	uint32_t destination;
	int32_t message_id;
	bool id_valid;
};

/* mach/syscall_sw.h: arm64 mach_msg2_trap is -47. Use only the scalar
 * fields packed as in ipc/mach_msg.c. Never follow a user address. The
 * sampled thread must still be in the same uninterrupted wait. */
static struct sb_ipc_sample
sb_ipc_read(thread_t thread, const arm_saved_state_t *state, unsigned switches, uint64_t last, unsigned hint)
{
	struct sb_ipc_sample sample = { 0 };
	if (hint != kThreadWaitPortReceive && hint != kThreadWaitPortSend) return sample;
	spl_t level = splsched();
	thread_lock(thread);
	if ((thread->state & (TH_WAIT | TH_RUN)) == TH_WAIT && thread->block_hint == hint &&
	    thread->c_switch == switches && thread_last_run_time(thread) == last &&
	    get_saved_state_svc_number(state) == -47) {
		uint64_t options = get_saved_state_reg(state, 1);
		uint64_t ports = get_saved_state_reg(state, 3);
		uint32_t destination = (uint32_t)ports, reply = (uint32_t)(ports >> 32);
		uint32_t receive = (uint32_t)(get_saved_state_reg(state, 5) >> 32);
		if (hint == kThreadWaitPortSend && (options & MACH_SEND_MSG) && MACH_PORT_VALID(destination)) {
			/* A send can wait for space without asking for a reply. */
			sample.destination = destination;
			sample.message_id = (int32_t)(get_saved_state_reg(state, 4) >> 32);
			sample.id_valid = true;
		} else if ((options & MACH_RCV_MSG) && MACH_PORT_VALID(destination) && MACH_PORT_VALID(receive)) {
			if ((options & MACH_SEND_MSG) && reply == receive) {
				/* Request and receive on its reply right in one trap. */
				sample.destination = destination;
				sample.message_id = (int32_t)(get_saved_state_reg(state, 4) >> 32);
				sample.id_valid = true;
			} else if (!(options & MACH_SEND_MSG) && (options & MACH_RCV_SYNC_WAIT) &&
			    hint == kThreadWaitPortReceive) {
				/* Explicit sync destination only. No outgoing message ID. */
				sample.destination = destination;
			}
		}
	}
	thread_unlock(thread);
	splx(level);
	return sample;
}

/* Called with a task reference and nothing locked. The reference also
 * keeps its space alive. Translate a send right without taking it or
 * retaining the port. Ownership is current at lookup, not a send history. */
static int
sb_ipc_report(task_t task, int pid, uint64_t tid, uint64_t at, uint64_t off_cpu,
    unsigned hint, struct sb_ipc_sample sample, unsigned source)
{
	extern void hakios_tl(const char *format, ...) __printflike(1, 2);
	static uint64_t previous[3];
	static unsigned reports[3];
	uint64_t off_cpu_ns;
	absolutetime_to_nanoseconds(off_cpu, &off_cpu_ns);
	if (off_cpu_ns < 250 * NSEC_PER_MSEC) return -1;
	lck_spin_lock(&user_trace_lock);
	bool allowed = reports[source] < 96 && (!reports[source] ||
	    (at > previous[source] && at - previous[source] >= NSEC_PER_SEC));
	if (allowed) {
		previous[source] = at;
		reports[source]++;
	}
	lck_spin_unlock(&user_trace_lock);
	if (!allowed) return -1;

	ipc_port_t port;
	int receiver = -1;
	unsigned depth = 0, limit = 0;
	bool resolved = ipc_port_translate_send(task->itk_space, sample.destination, &port) == KERN_SUCCESS;
	if (resolved) {
		receiver = ipc_port_get_receiver_task_locked(port, NULL);
		depth = port->ip_messages.imq_msgcount;
		limit = port->ip_messages.imq_qlimit;
		ip_mq_unlock(port);
	}
	hakios_tl("sb-ipc: %s[%d] tid 0x%llx at %llu %s dest_name 0x%x resolved %u "
	    "receiver_pid %d id_valid %u msg_id %d off_cpu_us %llu queue %u/%u\n",
	    source == 2 ? "backboardd" : source == 1 ? "Setup" : "SpringBoard", pid, (unsigned long long)tid,
	    (unsigned long long)(at / 1000), hint == kThreadWaitPortSend ? "port_send" : "port_receive",
	    sample.destination, (unsigned)resolved, receiver, (unsigned)sample.id_valid, sample.message_id,
	    (unsigned long long)(off_cpu_ns / 1000), depth, limit);
	return off_cpu_ns > 250 * NSEC_PER_MSEC ? receiver : -1;
}

static void
ustacks_say(const char *line)
{
	printf("%s", line);
	if (ustacks_tname[0] != 0) {
		loader_log_line(line);
	}
}

static int
ustacks_sample(task_t task, struct proc *proc, bool workers)
{
	static struct {
		uint64_t tid, pc, lr, fp;
		int state;
		char name[64];          /* (bsd_getthreadname() copies MAXTHREADNAMESIZE, 64) */
	} snap[USTACKS_MAX_THREADS];
	char line[512];
	int at;
	vm_shared_region_t region;
	vm_map_t map;
	vm_map_switch_context_t old_map;  /* xnu-12377: switch returns an opaque context */
	thread_t thread;
	uint32_t slide = 0;
	unsigned count = 0;
	struct recount_times_mach first_times = { 0 };
	uint64_t first_runnable = 0;
	int first_cpu = -1, first_base = 0, first_priority = 0;
	unsigned first_switches = 0;
	uint32_t first_hint = 0;
	uint64_t first_off_cpu = 0;
	struct sb_ipc_sample rpc = { 0 };
	struct {
		bool valid;
		unsigned role, effective_role, apptype, clamp, effective_clamp, ceiling;
		unsigned qos, effective_qos, urgent, override, promote, bucket, mode;
	} policy = { 0 };
	unsigned limit = workers ? USTACKS_MAX_THREADS : ustacks_threads;
	int receiver = -1;
	const char *name = proc_name_address(proc);
	unsigned source = 0;
	bool sample_ipc = false, skip_main = workers;
	if (limit == 1 && sb_ipc_enabled >= 1 && sb_ipc_enabled <= 3 && ustacks_selected(name)) {
		if (sb_ipc_enabled == 3 && !strcmp(name, "backboardd")) source = 2;
		else if (sb_ipc_enabled >= 2 && !strcmp(name, "Setup")) source = 1;
		sample_ipc = source != 0 || !strcmp(name, "SpringBoard");
	}

	task_lock(task);
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		const arm_saved_state_t *state = get_user_regs(thread);
		bool main_ipc = sample_ipc;
		sample_ipc = false; /* A filtered-out first thread never selects a worker. */

		if (skip_main) {
			skip_main = false;
			continue;
		}
		if (count == USTACKS_MAX_THREADS || count >= limit || state == NULL || !is_saved_state64(state)) {
			continue;
		}
		snap[count].name[0] = 0;
		if (get_bsdthread_info(thread) != NULL) {
			bsd_getthreadname(get_bsdthread_info(thread), snap[count].name);
			snap[count].name[63] = 0;
		}
		if (ustacks_tname[0] != 0 && strcmp(ustacks_tname, "*") != 0 &&
		    strnstr(snap[count].name, ustacks_tname, sizeof(snap[count].name)) == NULL) {
			continue;
		}
		snap[count].tid = thread_tid(thread);
		snap[count].state = thread->state;
		/* With a single-thread sample, distinguish CPU time from waiting.
		 * The processor is only the last placement, not residency. */
		if (limit == 1) {
			/* Mode 3: correlate each selected main thread's priority with
			 * its role and QoS, even when runnable. Use the task lock we
			 * already hold and the thread policy spinlock. Keep accounting,
			 * IPC inspection and output outside this critical section. */
			spl_t level = 0;
			if (main_ipc && sb_ipc_enabled == 3) {
				level = splsched();
				thread_lock(thread);
				policy.valid = true;
				policy.role = task->requested_policy.trp_role;
				policy.effective_role = task->effective_policy.tep_role;
				policy.apptype = task->requested_policy.trp_apptype;
				policy.clamp = task->requested_policy.trp_qos_clamp;
				policy.effective_clamp = task->effective_policy.tep_qos_clamp;
				policy.ceiling = task->effective_policy.tep_qos_ceiling;
				policy.qos = thread->requested_policy.thrp_qos;
				policy.effective_qos = thread->effective_policy.thep_qos;
				policy.urgent = thread->effective_policy.thep_qos_ui_is_urgent;
				policy.override = thread->requested_policy.thrp_qos_override;
				policy.promote = thread->effective_policy.thep_qos_promote;
				policy.bucket = thread->th_sched_bucket;
				policy.mode = thread->sched_mode;
			}
			processor_t last = thread->last_processor;
			first_cpu = last ? (int)last->cpu_id : -1;
			first_base = thread->base_pri;
			first_priority = thread->sched_pri;
			first_switches = thread->c_switch;
			if (policy.valid) {
				thread_unlock(thread);
				splx(level);
			}
			/* Same cumulative runnable counter as thread_read_times().
			 * It includes time on CPU, updated at scheduler events. */
			first_runnable = timer_grab(&thread->runnable_timer);
			first_times = recount_thread_times(thread);
			/* A Mach message trap can sleep in either direction. Use
			 * scalar scheduler hints only. A live sample cannot safely
			 * walk the wait queue as a stopped stackshot does. */
			if ((snap[count].state & (TH_WAIT | TH_RUN)) == TH_WAIT) {
				uint64_t last = thread_last_run_time(thread);
				first_hint = (uint32_t)thread->block_hint;
				uint64_t now = mach_absolute_time();
				if (last && last < now && last == thread_last_run_time(thread) &&
				    (thread->state & (TH_WAIT | TH_RUN)) == TH_WAIT && first_switches == thread->c_switch) {
					first_off_cpu = now - last;
					if (main_ipc) {
						rpc = sb_ipc_read(thread, state, first_switches, last, first_hint);
					}
				}
			}
		}
		snap[count].pc = get_saved_state_pc(state);
		snap[count].lr = get_saved_state_lr(state);
		snap[count].fp = get_saved_state_fp(state);
		count++;
	}
	map = task->map;
	if (map != VM_MAP_NULL) {
		vm_map_reference(map);
	}
	task_unlock(task);
	if (map == VM_MAP_NULL) {
		return -1;
	}
	region = vm_shared_region_get(task);
	if (region != NULL) {
		slide = region->sr_slide;
		vm_shared_region_deallocate(region);
	}
	clock_sec_t secs;
	clock_usec_t usecs;

	uint64_t nanos;

	clock_get_system_microtime(&secs, &usecs);
	absolutetime_to_nanoseconds(mach_absolute_time(), &nanos);
	if (rpc.destination) {
		receiver = sb_ipc_report(task, proc_pid(proc), snap[0].tid, nanos, first_off_cpu, first_hint, rpc, source);
	}
	snprintf(line, sizeof(line), "ustacks: %s[%d] %u threads, shared cache slide 0x%x, uptime %lu.%03u, at %llu\n",
	    proc_name_address(proc), proc_pid(proc), count, slide, (unsigned long)secs, (unsigned)usecs / 1000, nanos / 1000);
	ustacks_say(line);

	old_map = vm_map_switch_to(map);
	for (unsigned i = 0; i < count; i++) {
		uint64_t frame[2], fp = snap[i].fp;

		/* (a thread that runs shows where it last came into the kernel, not where it is) */
		at = snprintf(line, sizeof(line), "ustacks:  thread 0x%llx%s%s%s%s: 0x%llx 0x%llx", (unsigned long long)snap[i].tid,
		    snap[i].name[0] ? " \"" : "", snap[i].name, snap[i].name[0] ? "\"" : "",
		    (snap[i].state & TH_RUN) ? " (running)" : "", (unsigned long long)snap[i].pc, (unsigned long long)snap[i].lr);
		for (int depth = 0; depth < USTACKS_MAX_FRAMES && plausible_user_address(fp) && (fp & 7) == 0; depth++) {
			if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
				break;
			}
			if (at < (int)sizeof(line) - 24) {
				at += snprintf(line + at, sizeof(line) - at, " 0x%llx", (unsigned long long)frame[1]);
			}
			if (frame[0] <= fp) {
				break;
			}
			fp = frame[0];
		}
		snprintf(line + at, sizeof(line) - at, "\n");
		ustacks_say(line);
	}
	vm_map_switch_back(old_map);
	vm_map_deallocate(map);
	if (limit == 1 && count == 1) {
		uint64_t runnable, user, sys;
		absolutetime_to_nanoseconds(first_runnable, &runnable);
		absolutetime_to_nanoseconds(first_times.rtm_user, &user);
		absolutetime_to_nanoseconds(first_times.rtm_system, &sys);
		snprintf(line, sizeof(line), "ustacks-cpu: %s[%d] tid 0x%llx at %llu last %d priority %d/%d "
		    "switches %u runnable_us %llu user_us %llu system_us %llu\n", proc_name_address(proc), proc_pid(proc),
		    (unsigned long long)snap[0].tid, nanos / 1000, first_cpu, first_base, first_priority,
		    first_switches, runnable / 1000, user / 1000, sys / 1000);
		ustacks_say(line);
		if (policy.valid) {
			snprintf(line, sizeof(line), "ustacks-policy: %s[%d] tid 0x%llx at %llu role %u/%u app %u "
			    "clamp %u/%u ceiling %u qos %u/%u urgent %u override %u promote %u bucket %u mode %u\n",
			    proc_name_address(proc), proc_pid(proc), (unsigned long long)snap[0].tid, nanos / 1000,
			    policy.role, policy.effective_role, policy.apptype, policy.clamp, policy.effective_clamp,
			    policy.ceiling, policy.qos, policy.effective_qos, policy.urgent, policy.override,
			    policy.promote, policy.bucket, policy.mode);
			ustacks_say(line);
		}
		if (first_off_cpu) {
			uint64_t off_cpu;
			const char *kind = first_hint == kThreadWaitPortSend ? "port_send" :
			    first_hint == kThreadWaitPortReceive ? "port_receive" : "other";
			absolutetime_to_nanoseconds(first_off_cpu, &off_cpu);
			snprintf(line, sizeof(line), "ustacks-wait: %s[%d] tid 0x%llx at %llu %s hint %u off_cpu_us %llu\n",
			    proc_name_address(proc), proc_pid(proc), (unsigned long long)snap[0].tid,
			    nanos / 1000, kind, first_hint, off_cpu / 1000);
			ustacks_say(line);
		}
	}
	return receiver;
}

static int
ustacks_task(task_t task, struct proc *proc)
{
	return ustacks_sample(task, proc, false);
}

static bool
ustacks_worker_budget(bool setup)
{
	static unsigned dumps;
	static uint64_t previous;
	uint64_t now;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	lck_spin_lock(&user_trace_lock);
	/* Keep the last three for Setup waiting on backboardd. */
	bool allowed = dumps < (setup ? 6U : 3U) &&
	    (!dumps || (now > previous && now - previous >= 2 * NSEC_PER_SEC));
	if (allowed) {
		previous = now;
		dumps++;
	}
	lck_spin_unlock(&user_trace_lock);
	return allowed;
}

/*
 * ustacks_now("top"): the processes that have had the processor since this was last asked (the
 * first time: since boot), each with its share of that time. A system that feels slow is either
 * busy -- this says with what -- or waiting for something, and the two look the same on the screen.
 */
#define USTACKS_TOP_TASKS 512
#define USTACKS_TOP_LINES 12

static void
ustacks_top(void)
{
	static struct {
		int pid;
		uint64_t total;                 /* user + system time so far, in Mach time units */
		uint64_t used;                  /* ... of it since the last time */
		char name[33];                  /* as long as a process name gets (2 * MAXCOMLEN + 1) */
	} now[USTACKS_TOP_TASKS];
	static struct {
		int pid;
		uint64_t total;
	} before[USTACKS_TOP_TASKS];
	static unsigned before_count;
	static uint64_t before_when;
	uint64_t when = mach_absolute_time(), elapsed = when - before_when, elapsed_ns, busy = 0;
	unsigned count = 0;
	task_t task;

	lck_mtx_lock(&tasks_threads_lock);
	queue_iterate(&tasks, task, task_t, tasks) {
		struct proc *proc = get_bsdtask_info(task);
		struct recount_times_mach times;

		if (count == USTACKS_TOP_TASKS || proc == NULL) {
			continue;
		}
		times = recount_task_times(task);
		now[count].pid = proc_pid(proc);
		now[count].total = times.rtm_user + times.rtm_system;
		strlcpy(now[count].name, proc_name_address(proc), sizeof(now[count].name));
		count++;
	}
	lck_mtx_unlock(&tasks_threads_lock);

	/* a process that was not there the last time has used all it has since */
	for (unsigned i = 0; i < count; i++) {
		uint64_t earlier = 0;

		for (unsigned j = 0; j < before_count; j++) {
			if (before[j].pid == now[i].pid) {
				earlier = before[j].total;
				break;
			}
		}
		now[i].used = now[i].total - MIN(earlier, now[i].total);
		busy += now[i].used;
	}
	absolutetime_to_nanoseconds(elapsed, &elapsed_ns);
	printf("top: in the last %llu ms the processor was busy %llu%% of the time\n", elapsed_ns / NSEC_PER_MSEC,
	    elapsed ? busy * 100 / elapsed : 0);
	for (unsigned i = 0; i < count; i++) {
		before[i].pid = now[i].pid;
		before[i].total = now[i].total;
	}
	before_count = count;
	before_when = when;
	for (unsigned line = 0; line < USTACKS_TOP_LINES && count != 0 && elapsed != 0; line++) {
		unsigned most = 0;

		for (unsigned i = 1; i < count; i++) {
			if (now[i].used > now[most].used) {
				most = i;
			}
		}
		if (now[most].used * 1000 / elapsed == 0) {
			break;
		}
		printf("top:  %3llu.%llu%%  %s[%d]\n", now[most].used * 100 / elapsed, now[most].used * 1000 / elapsed % 10,
		    now[most].name, now[most].pid);
		now[most].used = 0;
	}
}

/* Exact matches only. Keep the existing bound on the total number of
 * referenced tasks, including when services restart between samples. */
static bool
ustacks_selected(const char *name)
{
	if (name == NULL || name[0] == 0) return false;
	const char *start = ustacks_name;
	for (size_t i = 0; i < sizeof(ustacks_name); ++i) {
		if (ustacks_name[i] != ',' && ustacks_name[i] != 0) continue;
		size_t n = &ustacks_name[i] - start;
		if (n && !strncmp(name, start, n) && name[n] == 0) return true;
		if (ustacks_name[i] == 0) break;
		start = &ustacks_name[i + 1];
	}
	return false;
}

static void
ustacks_fire(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	static task_t found[8];
	int receivers[8], setup_receiver = -1;
	unsigned count = 0;
	task_t task;

	if (strcmp(ustacks_name, "top") == 0) {
		ustacks_top();
		goto again;
	}
	lck_mtx_lock(&tasks_threads_lock);
	queue_iterate(&tasks, task, task_t, tasks) {
		struct proc *proc = get_bsdtask_info(task);

		if (count < 8 && proc != NULL && ustacks_selected(proc_name_address(proc))) {
			task_reference(task);
			found[count++] = task;
		}
	}
	lck_mtx_unlock(&tasks_threads_lock);
	if (count == 0) {
		printf("ustacks: no process called %s\n", ustacks_name);
	}
	for (unsigned i = 0; i < count; i++) {
		struct proc *proc = get_bsdtask_info(found[i]);

		receivers[i] = proc != NULL ? ustacks_task(found[i], proc) : -1;
		if (sb_ipc_enabled == 3 && receivers[i] > 0 && !strcmp(proc_name_address(proc), "Setup")) {
			setup_receiver = receivers[i];
		}
	}
	/* All sender locks and map switches are gone. Reuse only a selected
	 * task reference, matched by both name and PID, once per sample. */
	if (sb_ipc_enabled == 3) {
		for (unsigned i = 0; i < count; i++) {
			struct proc *proc = get_bsdtask_info(found[i]);
			if (!proc || strcmp(proc_name_address(proc), "backboardd")) continue;
			int pid = proc_pid(proc);
			for (unsigned j = 0; j < count; j++) {
				if (pid > 0 && pid == receivers[j] && ustacks_worker_budget(pid == setup_receiver)) {
					ustacks_sample(found[i], proc, true);
					break;
				}
			}
		}
	}
	for (unsigned i = 0; i < count; i++) {
		task_deallocate(found[i]);
	}
again:
	if (ustacks_count != 0 && --ustacks_count == 0) {
		return;
	}
	if (ustacks_every != 0) {
		uint64_t deadline;

		clock_interval_to_deadline(ustacks_every, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(ustacks_call, deadline);
	}
}

/* The same at once, for whoever asks (a debugging key sequence, see bsd/dev/board/virtio_input.c). */
void ustacks_now(const char *name);

void
ustacks_now(const char *name)
{
	strlcpy(ustacks_name, name, sizeof(ustacks_name));
	if (ustacks_call == NULL) {
		ustacks_call = thread_call_allocate(ustacks_fire, NULL);
	}
	thread_call_enter(ustacks_call);
}

static void
ustacks_init(void)
{
	uint32_t at = 0;
	uint64_t deadline;

	if (!PE_parse_boot_argn("ustacks", ustacks_name, sizeof(ustacks_name)) ||
	    !PE_parse_boot_argn("ustacks_at", &at, sizeof(at)) || at == 0) {
		return;
	}
	PE_parse_boot_argn("ustacks_ms", &ustacks_every, sizeof(ustacks_every));
	PE_parse_boot_argn("ustacks_threads", &ustacks_threads, sizeof(ustacks_threads));
	PE_parse_boot_argn("ustacks_tname", ustacks_tname, sizeof(ustacks_tname));
	PE_parse_boot_argn("ustacks_count", &ustacks_count, sizeof(ustacks_count));
	ustacks_call = thread_call_allocate(ustacks_fire, NULL);
	clock_interval_to_deadline(at, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(ustacks_call, deadline);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, ustacks_init);
