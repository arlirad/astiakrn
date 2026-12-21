#pragma once

#include <astia/common.hpp>

namespace astia::boot::armv7::sun4i::irq {
    /// Timer interrupts delivered since the A10 timer was armed.
    extern u64 timer_ticks;

    /// Acknowledge, service, and complete the pending interrupt.  `frame`
    /// points at the interrupted context saved by the arch vector stub.
    void handle(u32* frame);
} // namespace astia::boot::armv7::sun4i::irq
