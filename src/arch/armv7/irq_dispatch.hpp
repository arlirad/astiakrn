#pragma once

#include <astia/common.hpp>

// Generic-kernel IRQ entry for the ARMv7 port.  The arch vector stub
// (vector.S) calls armv7_irq_dispatch; the GICv2 CPU interface identifies the
// line and this layer hands it to the registered handler.
namespace astia::arch {
    /// Dispatch one acknowledged GICv2 INTID to the handler registered for
    /// it.  False when no route owns the line.
    bool dispatch_irq_handler(u8 irq);
} // namespace astia::arch
