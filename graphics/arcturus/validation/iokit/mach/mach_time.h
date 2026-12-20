#pragma once
#include <mach/mach.h>

struct mach_timebase_info_data_t { uint32_t numer, denom; };
inline kern_return_t mach_timebase_info(mach_timebase_info_data_t* t) {
    *t = {125, 3};
    return KERN_SUCCESS;
}
inline uint64_t mach_continuous_time() { return 24000000; }  // 1 second
