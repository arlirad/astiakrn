#include "smp.hpp"

namespace astia::boot::sparc::sun4m::smp {
    bool start(const boot_info& info, cpu_result* results, u32 capacity, u32& online) {
        (void) info;

        if (results == nullptr || capacity < 1)
            return false;

        results[0] = {0, true};
        online     = 1;

        return true;
    }
} // namespace astia::boot::sparc::sun4m::smp
