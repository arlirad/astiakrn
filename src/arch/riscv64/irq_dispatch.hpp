#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv64 {
    void configure_plic_irq_context(u64 base, u32 context);

    /// Run the handler registered for a PLIC IRQ that the trap entry
    /// claimed.  True when a handler ran.
    bool dispatch_irq(u32 irq);
} // namespace astia::arch::riscv64
