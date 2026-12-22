#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/common.hpp>

// Platform-provided interrupt hook for the USB OTG controller.  The MUSB
// driver lives in a module, which cannot reach the platform's interrupt
// controller directly; the port owns the line and unmasks it here.
namespace astia::dev {
    /// Claim the OTG controller interrupt line and attach `handler`.
    /// Returns false when the line is taken or the platform has no OTG IRQ.
    bool otg_irq_attach(astia::arch::irq_handler handler);
} // namespace astia::dev
