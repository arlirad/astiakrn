#pragma once

#include <astia/common.hpp>

namespace astia::boot::i686::pc::irq {
    /// PIT frequency the stage arms; each tick is one IRQ0.
    constexpr u32 timer_hz = 100;

    /// Timer interrupts delivered since the PIT was armed.
    extern u32 timer_ticks;
} // namespace astia::boot::i686::pc::irq
