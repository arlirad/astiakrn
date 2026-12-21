#pragma once

#include <astia/common.hpp>

// Allwinner A10 interrupt controller (INTC).  It is not a GIC: the CPU
// takes a single IRQ line, the controller exposes the acknowledged source
// through its vector register, and a source deasserts its pending bit when
// the device clears the underlying condition (there is no explicit EOI).
namespace astia::plat::sun4i::intc {
    /// Value returned by acknowledge() when no source is pending.
    constexpr u32 spurious = 0xffffffffu;

    /// Number of 32-bit interrupt banks in the A10 controller.
    constexpr u32 banks = 3;

    void initialize();

    /// Unmask one interrupt line (0-based A10 IRQ number).
    void enable(u32 irq);

    /// Mask one interrupt line.
    void disable(u32 irq);

    /// Read the vector register: the pending IRQ number, or `spurious`.
    u32 acknowledge();

    /// Raw pending word for one bank (bit set: source asserted).
    u32 pending(u32 bank);

    /// Raw enable word for one bank.
    u32 enabled(u32 bank);

    /// Raw mask word for one bank.
    u32 masked(u32 bank);

    /// Complete a serviced interrupt.  The A10 has no EOI register; the
    /// pending bit drops when the source deasserts its line.
    void end(u32 irq);
} // namespace astia::plat::sun4i::intc
