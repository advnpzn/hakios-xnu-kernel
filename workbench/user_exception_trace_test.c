/*
 * What the kernel says of a user thread's exception, and of a program's abort() (arch/arm64/kernel/user_exception_trace.c),
 * compiled as it is. The thread's registers are a saved state the test fills, the program's memory an array that
 * copyin() and copyinstr() read, the clock one the test moves, and the console a buffer the test reads.
 *
 *   user_exception_trace_test SCENARIO      one scenario a process
 */
#include "fakekernel.h"
#include "mach/arm/thread_status.h"

typedef int exception_type_t;
typedef int64_t *mach_exception_data_t;
typedef unsigned int mach_msg_type_number_t;
#define EXC_BAD_ACCESS          1
#define EXC_BAD_INSTRUCTION     2
#define EXC_ARITHMETIC          3
#define EXC_SOFTWARE            5
#define EXC_BREAKPOINT          6
#define MACH_VM_MAX_ADDRESS     0x0000000fc0000000ull
#define TUNABLE(type, var, name, value)         type var = value
#define STARTUP(phase, rank, fn)                __attribute__((unused)) static void (*const startup_##fn)(void) = fn

/* tasks and threads: one of each, the one that trapped, and an empty list of all tasks */
typedef struct queue_entry {
	struct queue_entry *next, *prev;
} queue_head_t, queue_chain_t;
#define queue_iterate(head, elt, type, field) \
	for ((elt) = (type)(void *)(head)->next; (void *)(elt) != (void *)(head); (elt) = (type)(void *)(elt)->field.next)
typedef struct fake_map { int unused; } *vm_map_t;
#define VM_MAP_NULL             ((vm_map_t)NULL)
typedef void *vm_map_switch_context_t;
struct fake_task {
	queue_chain_t tasks;
	queue_head_t threads;
	vm_map_t map;
	void *itk_space;
	struct { unsigned trp_role, trp_apptype, trp_qos_clamp; } requested_policy;
	struct { unsigned tep_role, tep_qos_clamp, tep_qos_ceiling; } effective_policy;
};
typedef struct fake_task *task_t;
typedef struct fake_processor {
	unsigned cpu_id;
} *processor_t;
struct recount_times_mach {
	uint64_t rtm_user, rtm_system;
};
struct fake_thread {
	queue_chain_t task_threads;
	int state;
	processor_t last_processor;
	int base_pri, sched_pri;
	unsigned c_switch;
	uint64_t runnable_timer;
	uint32_t block_hint;
	uint64_t last_run_time;
	struct recount_times_mach times;
	struct { unsigned thrp_qos, thrp_qos_override; } requested_policy;
	struct { unsigned thep_qos, thep_qos_ui_is_urgent, thep_qos_promote; } effective_policy;
	unsigned th_sched_bucket, sched_mode;
};
#define TH_WAIT                 0x01
#define TH_RUN                  0x04
#define kThreadWaitPortReceive  0x02
#define kThreadWaitPortSend     0x04
static uint64_t thread_last_run_time(thread_t thread) { return thread->last_run_time; }
static struct fake_task the_task, kernel_task_itself, bb_task;
static struct fake_thread the_thread, bb_main, bb_worker;
static arm_saved_state_t the_state;
static char the_proc, bb_proc;
static task_t kernel_task = &kernel_task_itself;
#define current_thread()        (&the_thread)
static task_t get_threadtask(thread_t thread) { return thread == &the_thread ? &the_task : NULL; }
static const arm_saved_state_t *get_user_regs(thread_t thread) { return thread == &the_thread || thread == &bb_main || thread == &bb_worker ? &the_state : NULL; }
static struct proc *get_bsdtask_info(task_t task)
{
	if (task == &bb_task) return (struct proc *)(void *)&bb_proc;
	return task == &the_task ? (struct proc *)(void *)&the_proc : NULL;
}
static char *fake_name = "crashy";
char *proc_name_address(struct proc *p) { return (void *)p == &bb_proc ? "backboardd" : fake_name; }
static int test_pid(struct proc *p) { return (void *)p == &bb_proc ? 65 : fake_pid; }
#define proc_pid test_pid
/* Host model of the task's send-right lookup and scheduler locking.
 * Nested scheduler and port locks or logging while locked fail the test. */
typedef int spl_t;
typedef struct fake_ipc_port {
	struct { uint16_t imq_msgcount, imq_qlimit; } ip_messages;
} *ipc_port_t;
#define MACH_SEND_MSG 1
#define MACH_RCV_MSG 2
#define MACH_RCV_SYNC_WAIT 0x4000
#define MACH_PORT_VALID(n) ((n) && (n) != UINT32_MAX)
static struct fake_ipc_port fake_port = { { 4, 5 } };
static unsigned ipc_lookups, ipc_unlocks, scheduler_locks, ipc_logs;
static bool at_sched, scheduler_locked, port_locked, task_locked, changed;
static char ipc_line[256];
static int get_saved_state_svc_number(const arm_saved_state_t *state) { return (int)state->x[16]; }
static spl_t splsched(void) { if (at_sched) abort(); at_sched = true; return 0; }
static void splx(spl_t x) { if (!at_sched || scheduler_locked || x) abort(); at_sched = false; }
static void thread_lock(thread_t th)
{
	if (!at_sched || !task_locked || scheduler_locked || port_locked) abort();
	scheduler_locked = true;
	scheduler_locks++;
	if (changed) th->c_switch++;
}
static void thread_unlock(thread_t th)
{
	(void)th;
	if (!at_sched || !scheduler_locked) abort();
	scheduler_locked = false;
}
static int ipc_port_translate_send(void *space, uint32_t name, ipc_port_t *port)
{
	if (task_locked || at_sched || scheduler_locked || port_locked || space != &the_task) abort();
	ipc_lookups++;
	if (name != 0x123) return KERN_FAILURE;
	port_locked = true;
	*port = &fake_port;
	return KERN_SUCCESS;
}
static int ipc_port_get_receiver_task_locked(ipc_port_t port, task_t *owner)
{
	if (!port_locked || port != &fake_port || owner) abort();
	return 65;
}
static void ip_mq_unlock(ipc_port_t port)
{
	if (!port_locked || port != &fake_port) abort();
	port_locked = false;
	ipc_unlocks++;
}
void hakios_tl(const char *format, ...) __printflike(1, 2);
void hakios_tl(const char *format, ...)
{
	if (task_locked || at_sched || scheduler_locked || port_locked) abort();
	ipc_logs++;
	va_list list;
	va_start(list, format);
	vsnprintf(ipc_line, sizeof(ipc_line), format, list);
	va_end(list);
}


static void task_lock(task_t task) { (void)task; task_locked = true; }
static void task_unlock(task_t task) { (void)task; task_locked = false; }
static unsigned refs;
static void task_reference(task_t task) { (void)task; refs++; }
static void task_deallocate(task_t task) { (void)task; if (!refs--) abort(); }
static uint64_t thread_tid(thread_t thread)
{
	if (thread == &bb_worker && refs != 2) abort();
	return thread == &bb_worker ? 2 : 1;
}
static void *get_bsdthread_info(thread_t thread) { (void)thread; return NULL; }
void bsd_getthreadname(void *uth, char *buffer) { (void)uth; buffer[0] = 0; }
static void vm_map_reference(vm_map_t map) { (void)map; }
static void vm_map_deallocate(vm_map_t map) { (void)map; }
static vm_map_switch_context_t vm_map_switch_to(vm_map_t map) { (void)map; return NULL; }
static void vm_map_switch_back(vm_map_switch_context_t old) { (void)old; }
typedef struct vm_shared_region {
	uint32_t sr_slide;
} *vm_shared_region_t;
static struct vm_shared_region the_region = { 0x1234000 };
static vm_shared_region_t vm_shared_region_get(task_t task) { return task == &the_task ? &the_region : NULL; }
static void vm_shared_region_deallocate(vm_shared_region_t region) { (void)region; }
static struct recount_times_mach recount_thread_times(thread_t thread)
{
	if (scheduler_locked || at_sched) abort();
	return thread->times;
}
static uint64_t timer_grab(const uint64_t *timer)
{
	if (scheduler_locked || at_sched) abort();
	return *timer;
}
static struct recount_times_mach recount_task_times(task_t task) { (void)task; return (struct recount_times_mach){ 0, 0 }; }
queue_head_t tasks = { &tasks, &tasks };
lck_mtx_t tasks_threads_lock = { PTHREAD_MUTEX_INITIALIZER };
static void thread_call_enter(thread_call_t call) { (void)call; }
static void clock_get_system_microtime(clock_sec_t *secs, clock_usec_t *usecs) { *secs = 0, *usecs = 0; }

static size_t
test_strlcpy(char *to, const char *from, size_t size)
{
	size_t length = strlen(from);

	if (size != 0) {
		size_t n = length < size - 1 ? length : size - 1;

		memcpy(to, from, n);
		to[n] = 0;
	}
	return length;
}
#define strlcpy test_strlcpy

static char *
strnstr(const char *haystack, const char *needle, size_t length)
{
	size_t n = strlen(needle);

	for (size_t i = 0; i + n <= length && haystack[i] != 0; i++) {
		if (strncmp(haystack + i, needle, n) == 0) {
			return (char *)(uintptr_t)(haystack + i);
		}
	}
	return NULL;
}

/* the clock (absolute time is nanoseconds here) */
static uint64_t clock_now = 5 * NSEC_PER_SEC;
#define mach_absolute_time()    (clock_now)

/* the program's memory */
#define USER_BASE               0x100000000ull
static uint8_t user_mem[4096];

static bool
in_user(user_addr_t address, size_t length)
{
	return address >= USER_BASE && address - USER_BASE <= sizeof(user_mem) && length <= sizeof(user_mem) - (address - USER_BASE);
}

static int
user_copyin(user_addr_t from, void *to, size_t length)
{
	if (!in_user(from, length)) {
		return EFAULT;
	}
	memcpy(to, &user_mem[from - USER_BASE], length);
	return 0;
}

static int
copyinstr(user_addr_t from, char *to, vm_size_t max, vm_size_t *done)
{
	for (vm_size_t i = 0; i < max; i++) {
		if (!in_user(from + i, 1)) {
			*done = i;
			return EFAULT;
		}
		to[i] = (char)user_mem[from + i - USER_BASE];
		if (to[i] == 0) {
			*done = i + 1;
			return 0;
		}
	}
	*done = max;
	return ENAMETOOLONG;
}

/* the console */
static char console[1 << 20];
static size_t console_length;

static void __printflike(1, 2)
console_printf(const char *format, ...)
{
	if (scheduler_locked || at_sched || port_locked || task_locked) abort();
	va_list args;

	va_start(args, format);
	int n = vsnprintf(console + console_length, sizeof(console) - console_length, format, args);
	va_end(args);
	if (n > 0) {
		console_length += (size_t)n < sizeof(console) - console_length ? (size_t)n : sizeof(console) - console_length - 1;
	}
}

#define copyin  user_copyin
#define printf  console_printf
/* Keep the checked format type independent of the console stub. */
#undef __printflike
#define __printflike(a, b) __attribute__((format(__printf__, a, b)))
/* (a uint64_t is an unsigned long long in the kernel, which prints it so, and an unsigned long here) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat"
#include "../arch/arm64/kernel/user_exception_trace.c"
#pragma GCC diagnostic pop
#undef printf
#undef copyin

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* how many lines of the console begin with PREFIX */
static unsigned
lines(const char *prefix)
{
	unsigned count = 0;

	for (const char *line = console; *line != 0;) {
		const char *end = strchr(line, '\n');

		if (strncmp(line, prefix, strlen(prefix)) == 0) {
			count++;
		}
		if (end == NULL) {
			break;
		}
		line = end + 1;
	}
	return count;
}

/* a thread at pc 0x100004000 with three frames above it, x0 pointing at TEXT (if any), and systrace=1 */
static void
thread_with(const char *text)
{
	static const uint64_t frames[] = { USER_BASE + 0x210, 0x10000a000, USER_BASE + 0x220, 0x10000b000, 0, 0x10000c000 };

	memset(&the_state, 0, sizeof(the_state));
	memcpy(&user_mem[0x200], frames, sizeof(frames));
	the_state.pc = 0x100004000;
	the_state.x[30] = 0x100004100;
	the_state.sp = USER_BASE + 0x1f0;
	the_state.x[29] = USER_BASE + 0x200;
	if (text != NULL) {
		strcpy((char *)&user_mem[0x400], text);
		the_state.x[0] = USER_BASE + 0x400;
	}
	user_exception_trace_enabled = 1;
	fake_pid = 321;
	console_length = 0;
	console[0] = 0;
}

static void
exception(exception_type_t type)
{
	int64_t code[2] = { 1, 0x10 };

	user_exception_trace(type, code, 2, &the_thread);
}

/* an exception described as before: who, what, the registers, the slide, the text x0 points at, the frames */
static void
described(void)
{
	thread_with("Assertion failed: (x != 0)");
	exception(EXC_BAD_ACCESS);
	CHECK(strstr(console, "usertrap: crashy[321] exception 1 code 0x1 0x10: pc 0x100004000 lr 0x100004100 sp 0x1000001f0, "
	    "shared cache slide 0x1234000\n") != NULL, "%s", console);
	CHECK(strstr(console, "usertrap:   x0 -> \"Assertion failed: (x != 0)\"\n") != NULL, "%s", console);
	CHECK(lines("usertrap:   called from 0x10000") == 3, "%s", console);

	/* not a fatal-looking one, or systrace not set, or another thread's: nothing */
	thread_with(NULL);
	exception(EXC_SOFTWARE);
	user_exception_trace(EXC_BAD_ACCESS, NULL, 0, NULL);
	user_exception_trace_enabled = 0;
	exception(EXC_BAD_ACCESS);
	CHECK(console_length == 0, "%s", console);
}

/*
 * The text a register points at is the program's: a newline in it would make a line of the console's that looks like
 * the kernel's, an escape sequence would work the terminal. It is cut before the first character that is not printable.
 */
static void
text_cut_at_control(void)
{
	thread_with("Assertion failed\nusertrap:   called from 0x4141414141\033[2J");
	exception(EXC_BREAKPOINT);
	CHECK(strstr(console, "usertrap:   x0 -> \"Assertion failed\"\n") != NULL, "%s", console);
	CHECK(strstr(console, "0x4141414141") == NULL && strchr(console, '\033') == NULL, "%s", console);

	thread_with("All is well\033]0;owned\007");
	exception(EXC_BREAKPOINT);
	CHECK(strstr(console, "usertrap:   x0 -> \"All is well\"\n") != NULL && strchr(console, '\033') == NULL, "%s", console);

	thread_with("coffee\xc3\xa9 au lait");
	exception(EXC_BREAKPOINT);
	CHECK(strstr(console, "usertrap:   x0 -> \"coffee\"\n") != NULL, "%s", console);
}

/*
 * A program that takes exceptions in a loop (a SIGTRAP handler that returns, here a thousand in a second): ten
 * described, and after ten seconds the next one is, with how many were not.
 */
static void
exceptions_limited(void)
{
	thread_with(NULL);
	for (unsigned i = 0; i < 1000; i++) {
		exception(EXC_BREAKPOINT);
		clock_now += NSEC_PER_MSEC;
	}
	CHECK(lines("usertrap: crashy[321]") == 10, "%u described", lines("usertrap: crashy[321]"));
	CHECK(console_length < 4096, "%zu bytes on the console", console_length);
	clock_now += 10 * NSEC_PER_SEC;
	exception(EXC_BAD_ACCESS);
	CHECK(lines("usertrap: crashy[321]") == 11, "%u described", lines("usertrap: crashy[321]"));
	CHECK(strstr(console, "usertrap: 990 more exceptions and aborts were not described") != NULL, "%s", console + console_length / 2);
}

/* abort() with SIGABRT ignored, in a loop: the same, and it does not need systrace */
static void
aborts_limited(void)
{
	thread_with(NULL);
	user_exception_trace_enabled = 0;
	user_abort_trace();
	CHECK(strstr(console, "userabort: crashy[321] aborts, shared cache slide 0x1234000; called from: 0x10000a000 0x10000b000 "
	    "0x10000c000\n") != NULL, "%s", console);
	for (unsigned i = 0; i < 5000; i++) {
		user_abort_trace();
		clock_now += NSEC_PER_MSEC / 2;
	}
	CHECK(lines("userabort:") == 10, "%u described", lines("userabort:"));
	clock_now += 10 * NSEC_PER_SEC;
	user_abort_trace();
	CHECK(lines("userabort:") == 11, "%u described", lines("userabort:"));
	CHECK(strstr(console, "usertrap: 4991 more exceptions and aborts were not described") != NULL, "%s", console);
}

static void
thread_accounting(void)
{
	static struct fake_map map;
	static struct fake_processor cpu = { .cpu_id = 3 };
	const char *sample = "ustacks-cpu: crashy[321] tid 0x1 at 5000000 last 3 priority 37/45 "
	    "switches 89 runnable_us 4150000000 user_us 123456 system_us 7890\n";

	thread_with(NULL);
	the_task.map = &map;
	the_task.threads.next = the_task.threads.prev = &the_thread.task_threads;
	the_thread.task_threads.next = the_thread.task_threads.prev = &the_task.threads;
	the_thread.last_processor = &cpu;
	the_thread.base_pri = 37;
	the_thread.sched_pri = 45;
	the_thread.c_switch = 89;
	the_thread.runnable_timer = 4150000000999ull;
	the_thread.times = (struct recount_times_mach){ .rtm_user = 123456789, .rtm_system = 7890123 };
	strlcpy(ustacks_tname, "*", sizeof(ustacks_tname));
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(lines("ustacks:  thread") == 1 && !lines("ustacks-cpu:"), "default stack format: %s", console);

	ustacks_threads = 1;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(lines("ustacks-cpu:") == 1 && strstr(console, sample) && logged(sample), "single thread: %s", console);
	the_thread.last_processor = NULL;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(lines("ustacks-cpu:") == 2 && strstr(console, " last -1 priority 37/45 "), "no last processor: %s", console);
	strlcpy(ustacks_tname, "unmatched", sizeof(ustacks_tname));
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(lines("ustacks-cpu:") == 2, "filtered threads have no CPU sample: %s", console);
}

static void
thread_wait(void)
{
	static struct fake_map map;
	const char *receive = "ustacks-wait: crashy[321] tid 0x1 at 5000000 port_receive hint 2 off_cpu_us 500123\n";
	thread_with(NULL);
	the_task.map = &map;
	the_task.threads.next = the_task.threads.prev = &the_thread.task_threads;
	the_thread.task_threads.next = the_thread.task_threads.prev = &the_task.threads;
	strlcpy(ustacks_tname, "*", sizeof(ustacks_tname));
	the_thread.last_run_time = clock_now - 500123999;
	the_thread.block_hint = kThreadWaitPortReceive;
	the_thread.state = TH_WAIT;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(!lines("ustacks-wait:"), "default stack format: %s", console);
	ustacks_threads = 1;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(strstr(console, receive) && logged(receive), "receive: %s", console);
	clock_now += NSEC_PER_SEC;
	the_thread.block_hint = kThreadWaitPortSend;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(strstr(console, "port_send hint 4 off_cpu_us 1500123\n"), "send: %s", console);
	the_thread.block_hint = 10;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(strstr(console, "other hint 10 off_cpu_us 1500123\n"), "other wait: %s", console);
	the_thread.state = TH_RUN | TH_WAIT;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	the_thread.state = TH_WAIT;
	the_thread.last_run_time = 0;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	the_thread.last_run_time = clock_now + 1;
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(lines("ustacks-wait:") == 3, "transitional state or invalid switch time: %s", console);
}

static void
ipc_setup(void)
{
	static struct fake_map map;
	thread_with("this should stay outside the report");
	the_task.itk_space = &the_task;
	the_task.map = &map;
	the_task.threads.next = the_task.threads.prev = &the_thread.task_threads;
	the_thread.task_threads.next = the_thread.task_threads.prev = &the_task.threads;
	the_thread.state = TH_WAIT;
	the_thread.block_hint = kThreadWaitPortReceive;
	the_thread.last_run_time = clock_now - NSEC_PER_SEC;
	the_state.x[16] = (uint64_t)-47;
	the_state.x[1] = MACH_SEND_MSG | MACH_RCV_MSG;
	the_state.x[3] = 0xabc00000123ULL;
	the_state.x[4] = 0x48deadbeefULL;
	the_state.x[5] = 0xabc00000004ULL;
	fake_name = "SpringBoard";
	strlcpy(ustacks_name, "SpringBoard", sizeof(ustacks_name));
	ustacks_threads = 1;
}

static void
ipc_take(void)
{
	ustacks_task(&the_task, get_bsdtask_info(&the_task));
	CHECK(!at_sched && !scheduler_locked && !task_locked && !port_locked, "unbalanced locks");
}

static void
ipc_wait(void)
{
	ipc_setup();
	ipc_take();
	CHECK(!scheduler_locks && !ipc_logs && !ipc_lookups, "off by default");
	sb_ipc_enabled = 1;
	ipc_take();
	CHECK(ipc_lookups == 1 && ipc_unlocks == 1 && ipc_logs == 1, "one locked lookup");
	CHECK(!strcmp(ipc_line, "sb-ipc: SpringBoard[321] tid 0x1 at 5000000 port_receive dest_name 0x123 "
	    "resolved 1 receiver_pid 65 id_valid 1 msg_id 72 off_cpu_us 1000000 queue 4/5\n"), "%s", ipc_line);
	clock_now += NSEC_PER_SEC - 1;
	ipc_take();
	CHECK(ipc_lookups == 1 && ipc_logs == 1, "bounded sampling");
	clock_now++;
	strlcpy(ustacks_name, "SpringBoard,backboardd,Setup", sizeof(ustacks_name));
	fake_name = "Setup";
	ipc_take();
	fake_name = "backboardd";
	ipc_take();
	CHECK(ipc_lookups == 1 && ipc_logs == 1, "only SpringBoard in a multi-process capture");
	fake_name = "SpringBoard";
	the_thread.block_hint = kThreadWaitPortSend;
	ipc_take();
	CHECK(ipc_logs == 2 && strstr(ipc_line, "port_send dest_name 0x123"), "%s", ipc_line);
	clock_now += NSEC_PER_SEC;
	the_thread.block_hint = kThreadWaitPortReceive;
	the_state.x[1] = MACH_RCV_MSG | MACH_RCV_SYNC_WAIT;
	the_state.x[3] = 0x456;
	ipc_take();
	CHECK(ipc_lookups == 3 && ipc_unlocks == 2 && ipc_logs == 3 && strstr(ipc_line,
	    "dest_name 0x456 resolved 0 receiver_pid -1 id_valid 0 msg_id 0 "), "%s", ipc_line);
	CHECK(!strstr(ipc_line, "deadbeef") && !strstr(ipc_line, "this should"), "no voucher or user text");
	for (unsigned i = 0; i < 150; i++) {
		clock_now += NSEC_PER_SEC;
		ipc_take();
	}
	CHECK(ipc_logs == 96 && ipc_lookups == 96, "boot quota %u", ipc_logs);
}

static void
ipc_setup_send(void)
{
	ipc_setup();
	strlcpy(ustacks_name, "SpringBoard,backboardd,Setup", sizeof(ustacks_name));
	sb_ipc_enabled = 2;
	the_thread.block_hint = kThreadWaitPortSend;
	the_state.x[1] = MACH_SEND_MSG;
	the_state.x[3] = 0x123;
	the_state.x[5] = 0;
	fake_port.ip_messages.imq_msgcount = 5;
	fake_name = "backboardd";
	ipc_take();
	CHECK(!ipc_lookups && !ipc_logs, "no backboardd send samples");
	fake_name = "Setup";
	ipc_take();
	CHECK(ipc_logs == 1 && strstr(ipc_line, "Setup[321]") && strstr(ipc_line, "port_send dest_name 0x123") &&
	    strstr(ipc_line, "receiver_pid 65 id_valid 1 msg_id 72") && strstr(ipc_line, "queue 5/5"), "%s", ipc_line);
	fake_name = "SpringBoard";
	ipc_take();
	CHECK(ipc_logs == 2 && ipc_unlocks == 2 && strstr(ipc_line, "SpringBoard[321]"), "independent limits");
}

static void
ipc_workers(void)
{
	ipc_setup();
	strlcpy(ustacks_name, "SpringBoard,backboardd,Setup", sizeof(ustacks_name));
	sb_ipc_enabled = 3;
	the_thread.block_hint = kThreadWaitPortSend;
	the_state.x[1] = MACH_SEND_MSG;
	fake_name = "backboardd";
	ipc_take();
	CHECK(ipc_logs == 1 && strstr(ipc_line, "backboardd[321]") && strstr(ipc_line, "queue 4/5"), "%s", ipc_line);
	fake_name = "SpringBoard";
	tasks.next = &bb_task.tasks;
	bb_task.tasks.next = &the_task.tasks;
	the_task.tasks.next = &tasks;
	bb_task.map = the_task.map;
	bb_task.threads.next = &bb_main.task_threads;
	bb_main.task_threads.next = &bb_worker.task_threads;
	bb_worker.task_threads.next = &bb_task.threads;
	the_thread.last_run_time = clock_now - 250 * NSEC_PER_MSEC;
	ustacks_fire(NULL, NULL);
	CHECK(ipc_logs == 2 && !lines("ustacks:  thread 0x2"), "independent counters and >250ms required");
	for (unsigned i = 0; i < 8; i++) {
		clock_now += NSEC_PER_SEC;
		ustacks_fire(NULL, NULL);
		CHECK(!refs && lines("ustacks:  thread 0x2") == (i < 6 ? 1 + i / 2 : 3), "worker cadence %u", i);
		CHECK(lines("ustacks-policy: backboardd[65]") == i + 2, "only mains get policy samples");
	}
	fake_name = "Setup";
	for (unsigned i = 0; i < 4; i++) {
		clock_now += 2 * NSEC_PER_SEC;
		ustacks_fire(NULL, NULL);
	}
	CHECK(!refs && lines("ustacks:  thread 0x2") == 6 && lines("ustacks-cpu: backboardd[65]") == 13,
	    "Setup reserve, worker quota, one main sample per tick");
}

static void
ipc_policy(void)
{
	ipc_setup();
	fake_name = "Setup";
	strlcpy(ustacks_name, "SpringBoard,backboardd,Setup", sizeof(ustacks_name));
	the_thread.state = TH_RUN;
	the_task.requested_policy.trp_role = 6;
	the_task.effective_policy.tep_role = 6;
	the_task.requested_policy.trp_apptype = 5;
	the_task.effective_policy.tep_qos_ceiling = 4;
	the_thread.requested_policy.thrp_qos = 6;
	the_thread.effective_policy.thep_qos = 4;
	the_thread.th_sched_bucket = 3;
	the_thread.sched_mode = 3;
	for (sb_ipc_enabled = 0; sb_ipc_enabled < 3; sb_ipc_enabled++) ipc_take();
	CHECK(!lines("ustacks-policy:") && !scheduler_locks, "modes 0-2 unchanged");
	ipc_take();
	CHECK(scheduler_locks == 1 && !ipc_logs && strstr(console,
	    "ustacks-policy: Setup[321] tid 0x1 at 5000000 role 6/6 app 5 clamp 0/0 ceiling 4 "
	    "qos 6/4 urgent 0 override 0 promote 0 bucket 3 mode 3\n"), "non-UI clamp: %s", console);
	the_thread.state = TH_WAIT;
	the_task.requested_policy.trp_role = the_task.effective_policy.tep_role = 1;
	the_task.effective_policy.tep_qos_ceiling = 0;
	the_thread.effective_policy.thep_qos = 6;
	the_thread.effective_policy.thep_qos_ui_is_urgent = 1;
	the_thread.th_sched_bucket = 1;
	ipc_take();
	CHECK(scheduler_locks == 3 && ipc_logs == 1 && lines("ustacks-policy:") == 2 &&
	    strstr(console, "role 1/1 app 5 clamp 0/0 ceiling 0 qos 6/6 urgent 1"), "policy and IPC");
	fake_name = "unselected";
	ipc_take();
	CHECK(scheduler_locks == 3 && lines("ustacks-policy:") == 2, "no unselected thread");
}

static void
ipc_filters(void)
{
	ipc_setup();
	sb_ipc_enabled = 1;
	fake_name = "other";
	ipc_take();
	fake_name = "SpringBoard";
	ustacks_threads = 2;
	ipc_take();
	ustacks_threads = 1;
	the_thread.state = TH_RUN | TH_WAIT;
	ipc_take();
	the_thread.state = TH_WAIT;
	the_thread.block_hint = 10;
	ipc_take();
	CHECK(!scheduler_locks, "no scheduler lookup for unrelated samples");
	the_thread.block_hint = kThreadWaitPortReceive;
	the_state.x[16] = (uint64_t)-31;
	ipc_take();
	the_state.x[16] = (uint64_t)-47;
	the_state.x[1] = MACH_RCV_MSG;
	ipc_take();
	the_state.x[1] = MACH_SEND_MSG;
	ipc_take();
	the_state.x[1] = MACH_SEND_MSG | MACH_RCV_MSG;
	the_state.x[3] = 0xdef00000123ULL;
	ipc_take();
	the_state.x[3] = 0xabcffffffffULL;
	ipc_take();
	the_state.x[3] = 0xabc00000123ULL;
	changed = true;
	ipc_take();
	changed = false;
	the_thread.last_run_time = clock_now - 250 * NSEC_PER_MSEC + 1;
	ipc_take();
	CHECK(!ipc_logs && !ipc_lookups, "unexpected sample %s", ipc_line);
	the_thread.last_run_time--;
	ipc_take();
	CHECK(ipc_logs == 1 && ipc_unlocks == 1 && strstr(ipc_line, "off_cpu_us 250000"), "%s", ipc_line);
}

static void
process_selection(void)
{
	strlcpy(ustacks_name, "lsd,backboardd,thermalmonitord", sizeof(ustacks_name));
	CHECK(ustacks_selected("lsd") && ustacks_selected("backboardd") && ustacks_selected("thermalmonitord"),
	    "the complete names");
	CHECK(!ustacks_selected("ls") && !ustacks_selected("lsdaemon") && !ustacks_selected("") &&
	    !ustacks_selected("boardd"), "only complete names");
	strlcpy(ustacks_name, "SpringBoard", sizeof(ustacks_name));
	CHECK(ustacks_selected("SpringBoard") && !ustacks_selected("springboard"), "single name");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "described", described }, { "text_cut_at_control", text_cut_at_control },
		{ "process_selection", process_selection }, { "thread_accounting", thread_accounting },
		{ "thread_wait", thread_wait }, { "ipc_wait", ipc_wait }, { "ipc_filters", ipc_filters },
		{ "ipc_policy", ipc_policy }, { "ipc_setup_send", ipc_setup_send }, { "ipc_workers", ipc_workers },
		{ "exceptions_limited", exceptions_limited }, { "aborts_limited", aborts_limited },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
