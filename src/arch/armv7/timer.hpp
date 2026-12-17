#pragma once

#include <astia/common.hpp>

// ARM generic timer through CP15 (ARMv7-A cores that implement it, such as
// Cortex-A15).  The sun4i port will need its own platform timer instead: the
// A10's Cortex-A8 predates the generic timer.
namespace astia::arch::armv7::timer {
    /// CNTFRQ: the counter frequency in Hz, 0 when the core has no generic
    /// timer.
    u32 frequency();

    /// CNTPCT: the 64-bit physical counter.
    u64 physical_count();

    /// CNTP_TVAL: the physical timer's down-counter, in counter ticks.
    void set_physical_interval(u32 ticks);

    /// CNTP_CTL: unmask and enable the physical timer interrupt.
    void enable_physical_interrupt();

    /// CNTP_CTL: mask and disable the physical timer interrupt.
    void disable_physical_interrupt();

    /// CNTP_CVAL: absolute 64-bit compare value in counter ticks.  AArch32 has
    /// no direct read/write encoding that is universally supported, so this is
    /// programmed through CNTP_TVAL (CNTP_CVAL = CNTPCT + TVAL).
    void set_physical_compare(u64 deadline);

    /// CNTP_CVAL: the current absolute compare value, reconstructed from
    /// CNTPCT and CNTP_TVAL.
    u64 physical_compare();
} // namespace astia::arch::armv7::timer
