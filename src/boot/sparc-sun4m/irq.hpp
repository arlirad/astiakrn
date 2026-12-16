#pragma once

#include <astia/common.hpp>

// Boot-CPU interrupt dispatch for the sun4m stage.  It runs in C from the
// common trap entry, which spills the register ring first; handlers must stay
// shallow (the ring offers seven windows).
namespace astia::boot::sparc::sun4m::irq {
    /// Dispatch one hardware interrupt by its trap level (PSR.PIL level).
    void dispatch(u32 level);

    /// Arm the Slavio system timer, unmask its source and route it to this
    /// CPU.  `ticks_wanted` bounds the proof window.
    void start_timer(u32 ticks_wanted);

    /// Mask the timer source and stop the timer.
    void stop_timer();

    /// Timer interrupts delivered so far.
    u32 timer_ticks();
} // namespace astia::boot::sparc::sun4m::irq
