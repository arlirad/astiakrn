#pragma once

#include <astia/common.hpp>

namespace astia::boot::malta::irq {
    /// Timer interrupts handled by the bring-up stage.
    extern volatile u32 timer_ticks;

    /// Counts between timer interrupts.  Count runs at half the CPU clock;
    /// the value only has to be large enough to observe distinct interrupts.
    inline constexpr u32 timer_interval = 0x00100000;
} // namespace astia::boot::malta::irq
