#pragma once

#include <astia/common.hpp>

// Decrementer (SPR 22) and timebase helpers for the ppc64 pseries stage.
namespace astia::arch::ppc64 {
    constexpr u32 decrementer_budget = 5;

    /// Program the decrementer interval and reset the handled-tick counter.
    /// The handler re-arms the interval until the budget is reached.
    void decrementer_start(u32 interval, u32 budget);

    /// Ticks handled so far (volatile: updated from the interrupt handler).
    u32 decrementer_count();

    /// 64-bit timebase (SPR 268/269) read without tearing.
    u64 timebase_read();

    /// Timebase frequency published from the device tree.
    void set_timebase_frequency(u64 frequency_hz);
    u64  timebase_frequency();

    /// Set/clear MSR[EE] with the mtmsrd L=1 form, which only updates EE/RI.
    void interrupts_enable();
    void interrupts_disable();
} // namespace astia::arch::ppc64
