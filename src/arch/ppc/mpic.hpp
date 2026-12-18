#pragma once

#include <astia/common.hpp>

// Freescale OpenPIC (MPIC) on the e500.  The external interrupt input (IVOR4)
// is the CPU line every PCI INTx is delivered through; the controller's IACK
// register names the source, and the source registers program it.
namespace astia::arch::ppc::mpic {
    /// Program the register block at `effective_base` (already mapped CCSR)
    /// and install the external-input handler.  Once only.
    bool install(u64 effective_base);

    /// Claim one interrupt source.  The first claim programs it for CPU0 on
    /// the ordinary INT output and leaves it masked; unmask_irq_handler opens
    /// it once the line's listeners are linked.  Later claims share it.
    bool route(u32 source);

    /// Drop one claim.  `remaining` reports the claims still on the source;
    /// the last one masks it.
    bool release(u32 source, u32& remaining);

    /// Mask or unmask a claimed source.
    bool set_enabled(u32 source, bool enabled);
} // namespace astia::arch::ppc::mpic
