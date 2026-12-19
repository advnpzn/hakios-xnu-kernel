/*
 * A read-only static trust-cache query for the restore's XPC job loader.
 * Security.framework checks the detached signature over the file before
 * asking about its CodeDirectory hash. Only the hashes that the builder
 * independently verified in the pinned IPSW static cache are present here.
 * No dynamic cache, signature creation or change to MAC policy.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include "MiniDrivers.h"

#if __has_include("xpc_trust.h")
#include "xpc_trust.h"
#endif

#ifdef HAKIOS_XPC_CDHASHES
static const uint8_t trusted[][20] = HAKIOS_XPC_CDHASHES;

class AppleMobileFileIntegrity : public IOService
{
	OSDeclareDefaultStructors(AppleMobileFileIntegrity);
};

class MiniXPCTrustClient : public IOUserClient
{
	OSDeclareDefaultStructors(MiniXPCTrustClient);

	task_t owner;

public:
	virtual bool initWithTask(task_t task, void *securityID, UInt32 type, OSDictionary *props) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleMobileFileIntegrity, IOService);
OSDefineMetaClassAndStructors(MiniXPCTrustClient, IOUserClient);

bool
MiniXPCTrustClient::initWithTask(task_t task, void *securityID, UInt32 type, OSDictionary *props)
{
	if (type || !task || task != current_task() || !IOUserClient::initWithTask(task, securityID, type, props)) {
		return false;
	}
	owner = task;
	task_reference(owner);
	return true;
}

IOReturn
MiniXPCTrustClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
	if (!owner || owner != current_task()) {
		return kIOReturnNotPrivileged;
	}
	if (selector != 6) {
		return kIOReturnUnsupported;
	}
	if (!args || args->scalarInputCount != 1 || !args->scalarInput || args->scalarInput[0] != 1 ||
	    !args->structureInput || args->structureInputSize != sizeof(trusted[0]) || args->structureInputDescriptor ||
	    args->scalarOutputCount || args->structureOutputSize || args->structureOutputDescriptor) {
		return kIOReturnBadArgument;
	}
	for (const auto &hash : trusted) {
		if (memcmp(args->structureInput, hash, sizeof(hash)) == 0) {
			IOLog("XPC trust: restore cache CDHash matched\n");
			return kIOReturnSuccess;
		}
	}
	return kIOReturnNotFound;
}

IOReturn
MiniXPCTrustClient::clientClose(void)
{
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
MiniXPCTrustClient::free(void)
{
	if (owner) {
		task_deallocate(owner);
	}
	IOUserClient::free();
}
#endif

void
MiniXPCTrustStart(void)
{
#ifdef HAKIOS_XPC_CDHASHES
	IOService *resources = IOService::getResourceService();
	AppleMobileFileIntegrity *service = OSTypeAlloc(AppleMobileFileIntegrity);
	if (!resources || !service || !service->init() ||
	    !service->setProperty(kIOUserClientClassKey, "MiniXPCTrustClient") || !service->attach(resources)) {
		OSSafeReleaseNULL(service);
		return;
	}
	if (!service->start(resources)) {
		service->detach(resources);
		service->release();
		return;
	}
	service->setName("AppleMobileFileIntegrity");
	service->registerService();
	IOLog("XPC trust: static restore CDHash lookup ready\n");
#endif
}
