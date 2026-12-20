/*
 * An optional software watchdog for watchdogd on a return-capable loader.
 * hakios_watchdog=N publishes IOWatchdog with a timeout of 10..600 awake
 * seconds. It starts when watchdogd connects, survives a client death and
 * cannot recover a stopped kernel. No hardware reset is performed.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/proc_private.h>
#include <sys/vnode.h>
#include <pexpert/pexpert.h>

#include "MiniDrivers.h"
#include "hakios_watchdog.h"

extern "C" void hakios_watchdog_expired(void);
extern "C" void loader_request_return(const char *banner);
extern "C" void loader_log_line(const char *line);
extern "C" uint64_t hakios_watchdog_observer_uid;

class IOWatchdog : public IOService
{
	OSDeclareDefaultStructors(IOWatchdog);

	IOLock *             fLock;
	thread_call_t        fTimer;
	struct hk_watchdog   fState;
	uint32_t             fRejected;
	bool                 fTrace;
	bool                 fReportedPolicy;
	bool                 fObserve;
	static void fire(thread_call_param_t context, thread_call_param_t arg);

public:
	bool publish(IOService *resources, uint32_t seconds);
	bool claim(IOUserClient *client);
	void drop(IOUserClient *client);
	IOReturn invoke(IOUserClient *client, uint32_t selector, IOExternalMethodArguments *args);
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOWatchdog, IOService);

bool
IOWatchdog::publish(IOService *resources, uint32_t seconds)
{
	uint32_t trace = 0, observe = 0, manual = 1, board = 0, cell = 0;
	/* hakios_watchdog_trace=1 records real check-ins and a fatal report in the private loader log. */
	fTrace = PE_parse_boot_argn("hakios_watchdog_trace", &trace, sizeof(trace)) && trace == 1;
	/* hakios_watchdog_observe=1 records SpringBoard startup ping failures without terminating the shell.
	 * loader_return_after=0 selects manual return under host supervision.
	 * th_board=1 requires board cooling during service observation.
	 * battery=2 requires PM6150 monitoring during service observation. */
	fObserve = fTrace && seconds == 120 &&
	    PE_parse_boot_argn("hakios_watchdog_observe", &observe, sizeof(observe)) && observe == 1 &&
	    PE_parse_boot_argn("loader_return_after", &manual, sizeof(manual)) && !manual &&
	    PE_parse_boot_argn("th_board", &board, sizeof(board)) && board == 1 &&
	    PE_parse_boot_argn("battery", &cell, sizeof(cell)) && cell == 2;
	nanoseconds_to_absolutetime((uint64_t)seconds * NSEC_PER_SEC, &fState.period);
	fLock = IOLockAlloc();
	fTimer = thread_call_allocate_with_options(fire, this, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
	if (!fLock || !fTimer || !fState.period ||
	    !setProperty(kIOUserClientClassKey, "IOWatchdogUserClient") ||
	    !attach(resources)) {
		return false;
	}
	if (!IOService::start(resources)) {
		detach(resources);
		return false;
	}
	setName("IOWatchdog");
	registerService();
	IOLog("IOWatchdog: software timer available, %u awake seconds, waiting for watchdogd\n", seconds);
	return true;
}

void
IOWatchdog::free(void)
{
	if (fTimer) {
		thread_call_cancel_wait(fTimer);
		thread_call_free(fTimer);
	}
	if (fLock) {
		IOLockFree(fLock);
	}
	IOService::free();
}

bool
IOWatchdog::claim(IOUserClient *client)
{
	/* initWithTask has verified the daemon's executable vnode. Bind
	 * diagnostic policy to this exact process lifetime, not its name. */
	uint64_t uid = 0;
	if (fObserve) {
		proc_t sender = proc_self();
		if (sender) {
			uid = proc_uniqueid(sender);
			proc_rele(sender);
		}
	}
	IOLockLock(fLock);
	bool claimed = hk_watchdog_claim(&fState, client, mach_absolute_time());
	if (claimed) {
		__atomic_store_n(&hakios_watchdog_observer_uid, uid, __ATOMIC_RELEASE);
		thread_call_enter_delayed(fTimer, fState.deadline);
	}
	IOLockUnlock(fLock);
	if (claimed) {
		if (uid) loader_log_line("wd-policy: observing SpringBoard startup ping failures\n");
		IOLog("IOWatchdog: watchdogd[%d] connected, timer armed\n", proc_selfpid());
	}
	return claimed;
}

void
IOWatchdog::drop(IOUserClient *client)
{
	IOLockLock(fLock);
	bool held = fState.owner == client;
	if (held) __atomic_store_n(&hakios_watchdog_observer_uid, 0, __ATOMIC_RELEASE);
	hk_watchdog_release(&fState, client);
	IOLockUnlock(fLock);
	if (held) {
		IOLog("IOWatchdog: watchdogd disconnected, deadline retained\n");
	}
}

void
IOWatchdog::fire(thread_call_param_t context, __unused thread_call_param_t arg)
{
	IOWatchdog *service = static_cast<IOWatchdog *>(context);
	IOLockLock(service->fLock);
	struct hk_watchdog *wd = &service->fState;
	bool missed = hk_watchdog_fire(wd, mach_absolute_time());
	if (!wd->expired && wd->deadline) {
		/* A check-in can race a dispatched callback. Recheck the deadline. */
		thread_call_enter_delayed(service->fTimer, wd->deadline);
	}
	IOLockUnlock(service->fLock);
	if (missed) {
		hakios_watchdog_expired();
	}
}

IOReturn
IOWatchdog::invoke(IOUserClient *client, uint32_t selector, IOExternalMethodArguments *args)
{
	if (!args) {
		return kIOReturnBadArgument;
	}
	if (selector == HK_WD_PANIC && !args->asyncWakePort && !args->scalarInputCount &&
	    args->structureInput && !args->structureInputDescriptor &&
	    !args->structureOutputDescriptor && !args->structureVariableOutputData) {
		/* watchdogd traps if this method returns. Preserve the real fatal
		 * transition, including in a diagnostic session. */
		IOLockLock(fLock);
		bool stop = hk_watchdog_escalate(&fState, client, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize);
		IOLockUnlock(fLock);
		if (stop) {
			if (fTrace) {
				const uint8_t *data = static_cast<const uint8_t *>(args->structureInput);
				for (unsigned i = 0; i < HK_WD_REPORT_BYTES; i += HK_WD_REPORT_PART) {
					char text[2 * HK_WD_REPORT_PART + 1], line[192];
					hk_watchdog_part(text, data + i);
					snprintf(line, sizeof(line), "wd-report: %u %s\n", i, text);
					loader_log_line(line);
				}
			}
			loader_request_return("\n--- watchdogd requested panic, returning to loader ---\n");
			return kIOReturnAborted;
		}
		return kIOReturnBadArgument;
	}
	if (args->asyncWakePort || args->scalarInputCount || args->structureInputSize ||
	    args->structureInputDescriptor || args->structureOutputDescriptor || args->structureVariableOutputData) {
		/* A failure report can use a different method shape than a check-in.
		 * Share the rejection budget. Never map or log the report itself. */
		IOLockLock(fLock);
		bool trace = fRejected < 8;
		if (trace) {
			fRejected++;
		}
		IOLockUnlock(fLock);
		if (trace) {
			char line[192];
			snprintf(line, sizeof(line),
			    "IOWatchdog: rejected selector %u scalars %u/%u bytes %u/%u descriptors %llu/%llu async %d variable %d\n",
			    selector, args->scalarInputCount, args->scalarOutputCount,
			    args->structureInputSize, args->structureOutputSize,
			    args->structureInputDescriptor ? (unsigned long long)args->structureInputDescriptor->getLength() : 0ull,
			    args->structureOutputDescriptor ? (unsigned long long)args->structureOutputDescriptor->getLength() : 0ull,
			    !!args->asyncWakePort, !!args->structureVariableOutputData);
			loader_log_line(line);
		}
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	uint64_t prior = fState.deadline;
	enum hk_watchdog_result result = hk_watchdog_method(&fState, client, mach_absolute_time(),
	    selector, args->scalarOutputCount, args->structureOutputSize,
	    args->scalarOutput, static_cast<uint8_t *>(args->structureOutput));
	if (prior != fState.deadline) {
		thread_call_enter_delayed(fTimer, fState.deadline);
	}
	uint64_t count = fState.checkins;
	bool reportPolicy = fTrace && !fReportedPolicy && selector == HK_WD_DEFANGED && result == HK_WD_OK;
	if (reportPolicy) fReportedPolicy = true;
	bool logReject = result != HK_WD_OK && fRejected < 8;
	if (logReject) {
		fRejected++;
	}
	IOLockUnlock(fLock);
	if (logReject) {
		IOLog("IOWatchdog: rejected selector %u (result %d)\n", selector, (int)result);
	}
	if (reportPolicy) {
		loader_log_line("wd-policy: selector 5 enforce services\n");
	}
	switch (result) {
	case HK_WD_OK:
		if (selector == HK_WD_CHECKIN && (count <= 3 || count % 12 == 0)) {
			IOLog("IOWatchdog: watchdogd check-in %llu\n", count);
			if (fTrace) {
				char line[80];
				snprintf(line, sizeof(line), "wd-policy: watchdogd check-in %llu\n", count);
				loader_log_line(line);
			}
		}
		return kIOReturnSuccess;
	case HK_WD_BAD_ARGUMENT:
		return kIOReturnBadArgument;
	case HK_WD_NOT_OPEN:
		return kIOReturnNotOpen;
	case HK_WD_TOO_LATE:
		return kIOReturnTimeout;
	default:
		return kIOReturnUnsupported;
	}
}

class IOWatchdogUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOWatchdogUserClient);

	task_t fTask;
	IOWatchdog *fWatchdog;

public:
	virtual bool initWithTask(task_t task, void *securityID, UInt32 type, OSDictionary *props) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOWatchdogUserClient, IOUserClient);

/* Compare the actual executable vnode with the system's installed daemon.
 * A process name or a transferred connection is insufficient. */
static bool
watchdog_daemon(void)
{
	proc_t proc = proc_self();
	if (!proc) {
		return false;
	}
	vnode_t image = proc_getexecutablevnode(proc);
	proc_rele(proc);
	if (!image) {
		return false;
	}
	vnode_t daemon = NULL;
	bool match = false;
	if (!vnode_lookup("/usr/libexec/watchdogd", VNODE_LOOKUP_NOFOLLOW_ANY | VNODE_LOOKUP_NOCROSSMOUNT,
	    &daemon, vfs_context_kernel())) {
		match = image == daemon;
		vnode_put(daemon);
	}
	vnode_put(image);
	return match;
}

/*
 * After opening IOWatchdog, the 24B119 daemon looks up a separate
 * IOPropertyMatch { IOPMUPrimary = 1 } service for boot progress.
 * Keep those records in the registry for this boot only. No writes to
 * PMIC registers, NVRAM or storage and no changes to the deadline.
 */
class HakiosBootProgress : public IOService
{
	OSDeclareDefaultStructors(HakiosBootProgress);
public:
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosBootProgress, IOService);

IOReturn
HakiosBootProgress::setProperties(OSObject *properties)
{
	if (!watchdog_daemon()) {
		return kIOReturnNotPrivileged;
	}
	OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
	if (!dict || dict->getCount() != 1) {
		return kIOReturnBadArgument;
	}
	OSNumber *stage = OSDynamicCast(OSNumber, dict->getObject("IOPMUBootStage"));
	if (stage && stage->unsigned64BitValue() <= UINT8_MAX) {
		return setProperty("IOPMUBootStage", stage) ? kIOReturnSuccess : kIOReturnNoMemory;
	}
	OSString *app = OSDynamicCast(OSString, dict->getObject("IOPMUBootAppName"));
	if (app && app->getLength() <= 255) {
		return setProperty("IOPMUBootAppName", app) ? kIOReturnSuccess : kIOReturnNoMemory;
	}
	return kIOReturnUnsupported;
}

static bool
watchdog_progress_start(IOService *resources)
{
	HakiosBootProgress *progress = OSTypeAlloc(HakiosBootProgress);
	if (!progress || !progress->init() || !progress->setProperty("IOPMUPrimary", 1, 32) ||
	    !progress->attach(resources)) {
		OSSafeReleaseNULL(progress);
		return false;
	}
	if (!progress->start(resources)) {
		progress->detach(resources);
		progress->release();
		return false;
	}
	progress->setName("HakiosBootProgress");
	progress->registerService();
	IOLog("IOWatchdog: volatile PMU boot progress available\n");
	return true;
}

bool
IOWatchdogUserClient::initWithTask(task_t task, void *securityID, UInt32 type, OSDictionary *props)
{
	if (type != 1 || !task || task != current_task() ||
	    clientHasPrivilege(task, kIOClientPrivilegeAdministrator) != kIOReturnSuccess ||
	    !watchdog_daemon() || !IOUserClient::initWithTask(task, securityID, type, props)) {
		return false;
	}
	fTask = task;
	task_reference(fTask);
	return true;
}

bool
IOWatchdogUserClient::start(IOService *provider)
{
	IOWatchdog *watchdog = OSDynamicCast(IOWatchdog, provider);
	if (!watchdog || !IOUserClient::start(provider) || !watchdog->claim(this)) {
		return false;
	}
	fWatchdog = watchdog;
	fWatchdog->retain();
	return true;
}

IOReturn
IOWatchdogUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
	if (!fWatchdog || fTask != current_task() ||
	    clientHasPrivilege(fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
		return kIOReturnNotPrivileged;
	}
	return fWatchdog->invoke(this, selector, args);
}

IOReturn
IOWatchdogUserClient::clientClose(void)
{
	if (fWatchdog) {
		fWatchdog->drop(this);
	}
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOWatchdogUserClient::free(void)
{
	if (fWatchdog) {
		fWatchdog->drop(this);
		OSSafeReleaseNULL(fWatchdog);
	}
	if (fTask) {
		task_deallocate(fTask);
	}
	IOUserClient::free();
}

void
MiniIOWatchdogStart(void)
{
	uint32_t seconds = 0;
	if (!PE_parse_boot_argn("hakios_watchdog", &seconds, sizeof(seconds)) || !seconds) {
		return;
	}
	IOService *resources = IOService::getResourceService();
	if (!resources || !hk_watchdog_timeout_valid(seconds)) {
		IOLog("IOWatchdog: invalid timeout or missing resources\n");
		return;
	}
	if (!watchdog_progress_start(resources)) {
		IOLog("IOWatchdog: boot progress service unavailable\n");
		return;
	}
	IOWatchdog *watchdog = OSTypeAlloc(IOWatchdog);
	if (!watchdog || !watchdog->init() || !watchdog->publish(resources, seconds)) {
		OSSafeReleaseNULL(watchdog);
		IOLog("IOWatchdog: failed to publish\n");
		return;
	}
	/* The service owns a boot-lifetime timer, independent of client lifetime. */
}
