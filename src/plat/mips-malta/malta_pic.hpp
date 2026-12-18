#pragma once

#include <astia/common.hpp>

// The PIIX4 8259 pair on Malta.  ISA I/O ports are reached through the
// GT64120 I/O window at physical 0x18000000; the driver uses its uncached
// KSEG1 alias.  The pair's INT output is wired to CPU interrupt pin IP2.
namespace astia::plat::mips_malta::pic {
    /// Vector the master's IRQ0 lands on; IRQn is irq_base + n.
    inline constexpr u16 irq_base = 0x20;

    /// Remap the pair to [irq_base, irq_base + 16), 8086 mode, all masked.
    void remap();

    void mask(u8 irq);
    void unmask(u8 irq);

    /// Acknowledge the highest-priority request through the GT64120 IACK
    /// register and return its vector (0 when nothing is pending).
    u32 acknowledge();

    /// Non-specific EOI for a vector from acknowledge(); slave vectors also
    /// EOI the master cascade.
    void eoi(u32 vector);

    /// PCI INTx are level-triggered: the ELCR must say so or the 8259 misses
    /// a still-asserted line after the EOI.
    void set_level_triggered(u8 irq, bool level);
} // namespace astia::plat::mips_malta::pic
