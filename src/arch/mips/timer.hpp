#pragma once

#include <astia/common.hpp>

namespace astia::arch::mips::timer {
    /// Arm the CP0 Count/Compare timer and unmask it (Status.IM7).  This also
    /// enables global interrupts (Status.IE); callers that need a different
    /// global state should save it around this call.
    void arm_periodic(u32 interval);
    void rearm();
    void disable();
    u32  interval();
} // namespace astia::arch::mips::timer
