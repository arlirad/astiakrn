#pragma once

#include <astia/common.hpp>

// Freescale OpenPIC (MPIC) on the e500.  The external interrupt input (IVOR4)
// is the CPU line every PCI INTx is delivered through; the controller's IACK
// register names the source, and the source registers program it.
namespace astia::arch::ppc::mpic {
    /// Program the register block at `effective_base` (already mapped CCSR)
    /// and install the external-input handler.  Once only.
    bool install(u64 effective_base);

    /// Claim one interrupt source.  `trigger` is the OpenPIC sense code from
    /// the interrupt-map (0 edge rising, 1 level low, 2 level high, 3 edge
    /// falling).  The first claim programs it for CPU0 on the ordinary INT
    /// output and leaves it masked; unmask_irq_handler opens it once the
    /// line's listeners are linked.  Later claims share it.
    bool route(u32 source, u32 trigger);

    /// Drop one claim.  `remaining` reports the claims still on the source;
    /// the last one masks it.
    bool release(u32 source, u32& remaining);

    /// Mask or unmask a claimed source.
    bool set_enabled(u32 source, bool enabled);

    /// Register values as the controller reports them back.
    struct source_state {
        u32 ivpr = 0;
        u32 idr  = 0;
        u32 ilr  = 0;
    };

    /// Read one source's IVPR/IDR/ILR back from the controller.
    bool read_source(u32 source, source_state& state);

    /// Boot-time proof that a real IVOR4 interrupt reaches the line dispatch:
    /// routes an unused source, checks its register readback and mask bit,
    /// then raises a software IPI whose vector names that source and checks
    /// the acknowledged vector and the post-EOI spurious read.
    struct delivery_probe {
        bool         delivered = false;
        u32          ack       = 0; ///< IACK value consumed by the handler.
        u32          spurious  = 0; ///< IACK value after EOI.
        u32          gcr       = 0;
        u32          ctpr      = 0;
        source_state source{};  ///< Registers with the source masked.
        source_state enabled{}; ///< IVPR after unmask.
        source_state masked{};  ///< IVPR after mask.
    };

    bool probe_delivery(delivery_probe& result);
} // namespace astia::arch::ppc::mpic
