#pragma once

#include <astia/arch/timer_source.hpp>
#include <astia/common.hpp>

// Allwinner A10 timer (PIT), Timer0.  The Cortex-A8 has no ARM generic
// timer, so the platform provides the tick source.  Timer0 counts down from
// the interval register at OSC24M and reloads itself in continuous mode.
// Timer1 serves as the free-running monotonic counter for the arch timer
// source contract (Linux's timer-sun4i reads it the same way, inverted).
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

    /// Timer-source descriptor for the arch timer contract: a 24 MHz
    /// monotonic counter (inverted free-running Timer1), a one-shot arm on
    /// Timer0 and its status ack.  Calling it starts the free-running
    /// counter; INTC routing for IRQ 22 stays with the board setup.
    astia::arch::timers::timer_source source();
} // namespace astia::plat::sun4i::timer
