// Test the real Gpu::wait and KernelGpu using the same selectors on both host chip builds.
#include <IOKit/IOKitLib.h>
#include <cerrno>
#include <cstring>

#include "arcturus-engine/a6xx.hpp"
#include "arcturus-engine/gpu.hpp"
#include "test.hpp"

using namespace arcturus::engine;

// No command encoder or cached surfaces in this binary.
void arcturus::engine::forgetSurfaceBuffers(const Gpu*) {}

namespace {
constexpr io_service_t service = 10;
constexpr io_connect_t primary = 11, waiter = 12;
constexpr uint32_t fenceType = 0x484b4657;  // BoardGPU.cpp ("HKFW")
enum Reply { Supported, MissingService, PrimaryDenied, Legacy, Unsupported, Short, WrongValue, WaiterDenied };
struct Mock {
    Reply reply;
    int opens = 0, probes = 0, releases = 0, waits = 0, maps = 0, unmaps = 0;
    int primaryCloses = 0, waiterCloses = 0;
    kern_return_t waitResult = KERN_SUCCESS;
    io_connect_t waitPort = 0;
    uint32_t lastSelector = 0;
    char page[64]{};
} mock{};
}  // namespace

io_service_t IOServiceGetMatchingService(mach_port_t port, const char* name) {
    CHECK_EQ(port, kIOMainPortDefault);
    CHECK(std::strcmp(name, "HakiosGPU") == 0);
    return mock.reply == MissingService ? 0 : service;
}

kern_return_t IOServiceOpen(io_service_t s, mach_port_t task, uint32_t type, io_connect_t* out) {
    CHECK_EQ(s, service);
    CHECK_EQ(task, mach_task_self());
    CHECK_EQ(mock.releases, 0);
    if (++mock.opens == 1) {
        CHECK_EQ(type, 0u);
        *out = primary;
        return mock.reply == PrimaryDenied ? kIOReturnBusy : KERN_SUCCESS;
    }
    CHECK_EQ(type, fenceType);
    CHECK_EQ(mock.probes, 1);
    *out = waiter;  // Even a nonzero output on error must never be used or closed.
    return mock.reply == WaiterDenied ? kIOReturnNoMemory : KERN_SUCCESS;
}

kern_return_t IOObjectRelease(io_service_t s) {
    CHECK_EQ(s, service);
    ++mock.releases;
    return KERN_SUCCESS;
}

kern_return_t IOServiceClose(io_connect_t port) {
    CHECK(port == primary || port == waiter);
    if (port == primary) ++mock.primaryCloses;
    else ++mock.waiterCloses;
    return KERN_SUCCESS;
}

kern_return_t IOConnectCallStructMethod(io_connect_t port, uint32_t selector, const void* in, size_t size,
                                       void* out, size_t* returned) {
    CHECK(in == out);
    CHECK_EQ(size, *returned);
    if (selector == kWaitFence) {
        ++mock.waits;
        mock.waitPort = port;
        CHECK_EQ(size, sizeof(MsmWaitFence));
        if (size != sizeof(MsmWaitFence)) return kIOReturnBadArgument;
        auto& w = *static_cast<const MsmWaitFence*>(in);
        CHECK_EQ(w.queueid, 5u);
        CHECK_EQ(w.fence, 17u);
        CHECK_EQ(w.flags, 0u);
        CHECK_EQ(w.timeout.seconds, 6);  // 1 second on the Mach clock plus the requested timeout
        CHECK_EQ(w.timeout.nanoseconds, 123);
        return mock.waitResult;
    }

    CHECK_EQ(port, primary);
    mock.lastSelector = selector;
    if (selector != kGetParam) return KERN_SUCCESS;
    CHECK_EQ(size, sizeof(MsmParam));
    if (size != sizeof(MsmParam)) return kIOReturnBadArgument;
    auto& p = *static_cast<MsmParam*>(out);
    CHECK_EQ(p.pipe, kPipe3D);
    if (p.param == kParamFaults) {
        p.value = 7;
        return KERN_SUCCESS;
    }
    CHECK_EQ(mock.releases, 0);
    ++mock.probes;
    CHECK_EQ(p.param, fenceType);
    CHECK_EQ(p.value, 0u);
    p.value = mock.reply == WrongValue ? 1 : fenceType;
    if (mock.reply == Short) --*returned;
    if (mock.reply == Legacy) return kIOReturnBadArgument;
    if (mock.reply == Unsupported) return kIOReturnUnsupported;
    return KERN_SUCCESS;
}

kern_return_t IOConnectMapMemory64(io_connect_t port, uint32_t handle, mach_port_t task,
                                   mach_vm_address_t* address, mach_vm_size_t* size, uint32_t flags) {
    CHECK_EQ(port, primary);
    CHECK_EQ(handle, 42u);
    CHECK_EQ(task, mach_task_self());
    CHECK_EQ(flags, kIOMapAnywhere);
    ++mock.maps;
    *address = uintptr_t(mock.page);
    *size = sizeof(mock.page);
    return KERN_SUCCESS;
}

kern_return_t IOConnectUnmapMemory64(io_connect_t port, uint32_t handle, mach_port_t task, mach_vm_address_t address) {
    CHECK_EQ(port, primary);
    CHECK_EQ(handle, 42u);
    CHECK_EQ(task, mach_task_self());
    CHECK_EQ(address, uintptr_t(mock.page));
    ++mock.unmaps;
    return KERN_SUCCESS;
}

TEST(iokit_primary_failure) {
    for (Reply reply : {MissingService, PrimaryDenied}) {
        mock = Mock{reply};
        std::string why;
        CHECK(!openKernelGpu(&why));
        CHECK(!why.empty());
        CHECK_EQ(mock.opens, int(reply != MissingService));
        CHECK_EQ(mock.releases, mock.opens);
        CHECK_EQ(mock.probes + mock.primaryCloses + mock.waiterCloses, 0);
    }
}

static void exercise(Reply reply) {
    mock = Mock{reply};
    const bool secondOpen = a6xx::kA618 && (reply == Supported || reply == WaiterDenied);
    const bool split = a6xx::kA618 && reply == Supported;
    std::string why;
    {
        auto t = openKernelGpu(&why);
        CHECK(t && why.empty());
        if (!t) return;
        CHECK_EQ(mock.releases, 1);
        auto* transport = t.get();
        Gpu gpu(std::move(t));
        auto wait = [&](kern_return_t result, int error) {
            mock.waitResult = result;
            int before = mock.waits;
            CHECK_EQ(gpu.wait(5, 17, 5000000123LL), error);
            CHECK_EQ(mock.waits, before + 1);  // Never retry, including on the other port.
            CHECK_EQ(mock.waitPort, split ? waiter : primary);
        };
        wait(kIOReturnTimeout, ETIMEDOUT);
        wait(kIOReturnBusy, EBUSY);
        wait(kIOReturnBadArgument, EINVAL);
        wait(kIOReturnUnsupported, ENOSYS);
        wait(KERN_SUCCESS, 0);

        CHECK_EQ(gpu.faults(), 7u);
        auto request = [&](Request r, auto data) {
            CHECK_EQ(transport->call(r, &data, sizeof(data)), 0);
            CHECK_EQ(mock.lastSelector, r);
        };
        request(kGemClose, DrmGemClose{});
        request(kGemNew, MsmGemNew{});
        request(kGemInfo, MsmGemInfo{});
        request(kGemCpuPrep, MsmGemCpuPrep{});
        request(kGemCpuFini, MsmGemCpuFini{});
        request(kGemSubmit, MsmGemSubmit{});
        request(kSubmitQueueNew, MsmSubmitQueue{});
        request(kSubmitQueueClose, uint32_t{});
        request(kHakiosHost, HakiosHost{});
        request(kHakiosSurface, HakiosSurface{});
        void* address = transport->map(42, sizeof(mock.page));
        CHECK(address == mock.page);
        transport->unmap(42, address);
        CHECK_EQ(mock.maps, 1);
        CHECK_EQ(mock.unmaps, 1);
        CHECK_EQ(mock.primaryCloses + mock.waiterCloses, 0);
    }
    CHECK_EQ(mock.probes, int(a6xx::kA618));
    CHECK_EQ(mock.opens, 1 + int(secondOpen));
    CHECK_EQ(mock.releases, 1);
    CHECK_EQ(mock.waiterCloses, int(split));
    CHECK_EQ(mock.primaryCloses, 1);
}

TEST(iokit_fence_capability) { exercise(Supported); }
TEST(iokit_legacy_driver) { exercise(Legacy); exercise(Unsupported); }
TEST(iokit_malformed_capability) { exercise(Short); exercise(WrongValue); }
TEST(iokit_failed_waiter_open) { exercise(WaiterDenied); }
