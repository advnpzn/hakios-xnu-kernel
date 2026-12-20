// The kernel's GPU driver (HakiosGPU) through its IOKit user client: the requests as struct-method calls whose
// selector is the request's number, and a buffer's memory as the client memory of the type that is its handle. The
// same as hakios's tools/mesa/hakios-drm/hakios.drm.c does for freedreno.
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

#include <cerrno>
#include <cstdio>

#include "arcturus-engine/gpu.hpp"

namespace arcturus::engine {

namespace {

class KernelGpu : public Transport {
public:
    KernelGpu(io_connect_t c, io_connect_t waiter) : c_(c), waiter_(waiter) { mach_timebase_info(&timebase_); }
    ~KernelGpu() override {
        if (waiter_) IOServiceClose(waiter_);
        IOServiceClose(c_);
    }

    int call(uint32_t request, void* data, size_t size) override {
        size_t returned = size;
        // The timeline belongs to the device. Handles and queue management
        // belong to c_. Never retry a timed-out or failed wait on either port.
        io_connect_t client = waiter_ && request == kWaitFence ? waiter_ : c_;
        kern_return_t r = IOConnectCallStructMethod(client, request, data, size, data, &returned);
        switch (r) {
        case KERN_SUCCESS: return 0;
        case kIOReturnNoMemory: return ENOMEM;
        case kIOReturnBadArgument: return EINVAL;
        case kIOReturnTimeout: return ETIMEDOUT;
        case kIOReturnBusy: return EBUSY;
        case kIOReturnNotFound: return ENOENT;
        case kIOReturnUnsupported: return ENOSYS;
        default:
            // the kernel's own answer would be lost in a plain EIO: a code no case names is a failure nobody has
            // looked at yet, so it is printed where it happens
            fprintf(stderr, "arcturus-engine: the driver's request %u answered %#x\n", request, unsigned(r));
            return EIO;
        }
    }

    void* map(uint32_t handle, uint64_t) override {
        mach_vm_address_t address = 0;
        mach_vm_size_t size = 0;
        // as the driver made the memory: write-combined, the way Linux hands it to freedreno
        if (IOConnectMapMemory64(c_, handle, mach_task_self(), &address, &size, kIOMapAnywhere) != KERN_SUCCESS) {
            return nullptr;
        }
        return reinterpret_cast<void*>(uintptr_t(address));
    }

    void unmap(uint32_t handle, void* address) override {
        IOConnectUnmapMemory64(c_, handle, mach_task_self(), mach_vm_address_t(uintptr_t(address)));
    }

    int64_t nowNs() override {
        // the driver's deadlines are of mach_continuous_time (drivers/gpu/hakios.gpu.cpp, millisecondsUntil)
        return int64_t(mach_continuous_time() * timebase_.numer / timebase_.denom);
    }

private:
    io_connect_t c_;
    io_connect_t waiter_;
    mach_timebase_info_data_t timebase_{};
};

}  // namespace

std::unique_ptr<Transport> openKernelGpu(std::string* why) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("HakiosGPU"));
    if (s == 0) {
        *why = "no HakiosGPU service: the kernel has not started the GPU (gpu=1, the firmware in fw-gpu/, the phone)";
        return nullptr;
    }
    io_connect_t c = 0;
    kern_return_t r = IOServiceOpen(s, mach_task_self(), 0, &c);
    io_connect_t waiter = 0;
#if ARCTURUS_ENGINE_A618
    // A blocking fence wait on the same IOKit connection holds up memory
    // maps. Ask first, as older drivers allocate a full client for any type.
    if (r == KERN_SUCCESS) {
        constexpr uint32_t kFenceClient = 0x484b4657;  // BoardGPU.cpp, "HKFW"
        MsmParam p{};
        p.pipe = kPipe3D;
        p.param = kFenceClient;
        size_t returned = sizeof(p);
        io_connect_t port = 0;
        if (IOConnectCallStructMethod(c, kGetParam, &p, sizeof(p), &p, &returned) == KERN_SUCCESS &&
            returned == sizeof(p) && p.value == kFenceClient &&
            IOServiceOpen(s, mach_task_self(), kFenceClient, &port) == KERN_SUCCESS) {
            waiter = port;
        }
    }
#endif
    IOObjectRelease(s);
    if (r != KERN_SUCCESS) {
        *why = "HakiosGPU would not open: error " + std::to_string(r);
        return nullptr;
    }
    return std::unique_ptr<Transport>(new KernelGpu(c, waiter));
}

}  // namespace arcturus::engine
