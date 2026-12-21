#pragma once

#include <astia/common.hpp>

namespace astia::boot::armv7::virt::irq {
    /// Timer interrupts delivered since the timer was armed.
    extern u64 timer_ticks;

    /// Reload value for each timer interrupt, in counter ticks.
    void set_timer_interval(u32 ticks);

    /// Acknowledge, service, and end the pending interrupt.  `frame` points at
    /// the interrupted context saved by the arch vector stub.
    void handle(u32* frame);
} // namespace astia::boot::armv7::virt::irq
