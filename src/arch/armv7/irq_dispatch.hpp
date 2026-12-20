#pragma once

#include <astia/common.hpp>

// Generic-kernel IRQ entry for the ARMv7 port.  The arch vector stub
// (vector.S) calls armv7_irq_dispatch; the GICv2 CPU interface identifies the
// line and this layer hands it to the registered handler.
namespace astia::arch {
    /// Dispatch one acknowledged GICv2 INTID to the handler registered for
    /// it.  The port has one u8 line namespace: a line is the low eight bits
    /// of the INTID, shared by local interrupts (SGI/PPI), the serial console
    /// and the PCI INTx bridge.  False when no route owns the line.
    bool dispatch_irq_handler(u8 irq);

    /// Hold the dispatch depth across a whole IRQ service (acknowledge,
    /// handler, end-of-interrupt).  Registration and teardown refuse while
    /// it is nonzero, so a handler cannot disappear between acknowledge and
    /// EOI.  Every enter must be paired with one leave.
    void enter_irq_dispatch();
    void leave_irq_dispatch();
} // namespace astia::arch
