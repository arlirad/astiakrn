#pragma once

#include <astia/common.hpp>

// e500 decrementer and timebase.  The timebase counts at the CPU's
// timebase-frequency; the decrementer counts down from a 32-bit reload value
// and raises IVOR10 when it passes zero.  TCR[DIE] and MSR[EE] gate delivery.
namespace astia::arch::ppc::timer {
    /// Timebase frequency in hertz, published by the boot stage from the
    /// device tree.  Zero until it has been read.
    void set_frequency(u32 hz);
    u32  frequency();

    /// Read the 64-bit timebase without tearing across the TBU update.
    u64 timebase();

    /// Low 32 bits of the timebase.
    u32 timebase_low();

    /// Load the decrementer with `ticks`.
    void set_decrementer(u32 ticks);

    /// Current decrementer value.
    u32 decrementer();

    /// Allow decrementer exceptions (TCR[DIE]).
    void enable_decrementer();

    /// Mask decrementer exceptions (TCR[DIE]).
    void disable_decrementer();

    /// Reload the decrementer after an exception and clear a pending status.
    void acknowledge(u32 reload);

    /// Set MSR[EE] so the core can take the exception.
    void enable_external_interrupt();

    /// Clear MSR[EE].
    void disable_external_interrupt();
} // namespace astia::arch::ppc::timer
