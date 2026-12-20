#pragma once
#include <cstdint>

using mach_port_t = uint32_t;
using mach_vm_address_t = uint64_t;
using mach_vm_size_t = uint64_t;
using kern_return_t = int;
constexpr auto KERN_SUCCESS = 0;
inline mach_port_t mach_task_self() { return 9; }
