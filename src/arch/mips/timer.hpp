#pragma once

#include <astia/common.hpp>

// CP0 Count/Compare timer service for the MIPS32 port.  The CP0 Count
// register counts at a fixed fraction of the CPU clock; the boot stage only
// proves delivery, so the generic graph uses a nominal 100 MHz count rate
// (10 ns per count) and a 100 Hz tick.  A real clock calibration belongs with
// the scheduler bring-up.
namespace astia::arch::mips::timer {
    inline constexpr u32 nominal_count_hz = 100000000u;
    inline constexpr u32 tick_hz          = 100u;
    inline constexpr u32 tick_interval    = nominal_count_hz / tick_hz;

    /// Arm the CP0 Count/Compare timer and unmask it (Status.IM7).  This also
    /// enables global interrupts (Status.IE); callers that need a different
    /// global state should save it around this call.
    void arm_periodic(u32 interval);
    void rearm();
    void disable();
    u32  interval();

    /// Account one delivered Compare interrupt.  Called by the exception
    /// dispatcher before the hook runs.
    void note_tick();
    u64  ticks();

    /// Nominal nanoseconds from the CP0 Count register.
    u64 now_ns();
    u32 resolution_ns();

    /// Program a one-shot deadline in nominal nanoseconds (0 clears it).
    void arm_next_event_ns(u64 deadline_ns);

    /// Deliver the registered arch timer hook, if any.
    void notify_tick_hook(bool from_user);
} // namespace astia::arch::mips::timer
