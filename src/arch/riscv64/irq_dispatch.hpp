#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv64 {
    /// Run the handler registered for a PLIC IRQ that the trap entry
    /// claimed.  True when a handler ran.
    bool dispatch_irq(u32 irq);
} // namespace astia::arch::riscv64
