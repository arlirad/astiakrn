#pragma once

#include <astia/common.hpp>

// CP0 Count/Compare timer for the MIPS64 stage.  Count runs at half the CPU
// clock; the bring-up stage only needs periodic interrupts, not wall time.
namespace astia::arch::mips64::timer {
    /// CP0 Count: the free-running 32-bit counter.
    u32 count();

    /// CP0 Compare: the value Count is matched against.
    u32 compare();

    /// CP0 Compare write.  Also acknowledges a pending timer interrupt: the
    /// CPU clears Cause.IP7 when Compare is written.
    void set_compare(u32 value);

    /// Program Compare for `interval` counts from now (and acknowledge).
    void rearm(u32 interval);

    /// Status.IM7: route the timer interrupt to the CPU.
    void enable_interrupt();

    /// Status.IE: accept interrupts.  Call after rearm() and
    /// enable_interrupt().
    void enable();

    /// Clear Status.IE.  Count and Compare keep running.
    void disable();

    /// Advance the generic tick counter and run the registered scheduler
    /// hook.  Called from the timer interrupt entry.
    void account_tick(bool from_user);

    /// Last deadline passed to arm_next_event(), 0 when unarmed.
    u64 next_event_deadline_ns();
} // namespace astia::arch::mips64::timer
