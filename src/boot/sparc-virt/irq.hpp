#pragma once

#include <astia/common.hpp>

// Boot-CPU interrupt support for the sun4m stage.  Interrupt entry is a
// leaf-only assembly path (src/arch/sparc/irq_entry.S); the C side only
// programs the Slavio timer and reads the tick count.
namespace astia::boot::sparc::virt::irq {
    /// Arm the Slavio system timer, unmask its source and route it to this
    /// CPU.  `ticks_wanted` bounds the proof window.
    void start_timer(u32 ticks_wanted);

    /// Mask the timer source and stop the timer.
    void stop_timer();

    /// Timer interrupts delivered so far.
    u32 timer_ticks();
} // namespace astia::boot::sparc::virt::irq
