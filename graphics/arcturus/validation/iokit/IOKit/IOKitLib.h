// Host stand-ins for the IOKit subset used by iokit_transport.cpp. Only for check-iokit.
#pragma once
#include <cstddef>
#include <mach/mach.h>

using io_service_t = mach_port_t;
using io_connect_t = mach_port_t;
constexpr mach_port_t kIOMainPortDefault = 0;
constexpr uint32_t kIOMapAnywhere = 1;
enum : kern_return_t {
    kIOReturnNoMemory = 1, kIOReturnBadArgument, kIOReturnTimeout, kIOReturnBusy,
    kIOReturnNotFound, kIOReturnUnsupported,
};

inline const char* IOServiceMatching(const char* name) { return name; }
io_service_t IOServiceGetMatchingService(mach_port_t, const char*);
kern_return_t IOServiceOpen(io_service_t, mach_port_t, uint32_t, io_connect_t*);
kern_return_t IOServiceClose(io_connect_t);
kern_return_t IOObjectRelease(io_service_t);
kern_return_t IOConnectCallStructMethod(io_connect_t, uint32_t, const void*, size_t, void*, size_t*);
kern_return_t IOConnectMapMemory64(io_connect_t, uint32_t, mach_port_t, mach_vm_address_t*, mach_vm_size_t*, uint32_t);
kern_return_t IOConnectUnmapMemory64(io_connect_t, uint32_t, mach_port_t, mach_vm_address_t);
