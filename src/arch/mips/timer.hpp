#pragma once

#include <astia/common.hpp>

namespace astia::arch::mips::timer {
    void arm_periodic(u32 interval);
    void rearm();
    void disable();
    u32  interval();
} // namespace astia::arch::mips::timer
