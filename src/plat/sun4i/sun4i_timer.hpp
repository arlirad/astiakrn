#pragma once

#include <astia/common.hpp>

// Allwinner A10 timer (PIT), Timer0.  The Cortex-A8 has no ARM generic
// timer, so the platform provides the tick source.  Timer0 counts down from
// the interval register at OSC24M and reloads itself in continuous mode.
namespace astia::plat::sun4i::timer {
    /// Stop Timer0, program a down-count interval and unmask its interrupt.
    void initialize(u32 interval_ticks);

    /// Start Timer0 in continuous (auto-reload) mode.
    void start();

    /// Stop Timer0.
    void stop();

    /// Acknowledge the Timer0 status bit (write-one-to-clear).
    void clear_irq();

    /// Current down-counter value.
    u32 current();

    /// Raw Timer0 registers, for diagnostics.
    u32 control();
    u32 interval();
    u32 status();
} // namespace astia::plat::sun4i::timer
