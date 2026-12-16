#pragma once

#include <astia/common.hpp>

// The two cascaded 8259 PICs on the PC.  Remapped so IRQ0..15 arrive as
// vectors [irq_base, irq_base+16) - the BIOS-era values collide with CPU
// exceptions 0..15.  Remap leaves every line masked; each driver unmasks
// its own line.  The i686 port of the x86_64 pic.

namespace astia::arch::i686::pic {
    constexpr u16 irq_base = 0x20;

    /// Remap master/slave to [irq_base, irq_base+16), 8086 mode, and mask
    /// all 16 lines.
    void remap();

    /// Mask a single IRQ line (0..15); everything else is unchanged.
    void mask(u8 irq);

    /// Unmask a single IRQ line (0..15); everything else stays masked.
    void unmask(u8 irq);

    /// Non-specific EOI for a vector in [irq_base, irq_base+16); slave
    /// vectors (IRQ8..15) need both EOIs because of the IRQ2 cascade.
    void eoi(u32 vector);
} // namespace astia::arch::i686::pic
