#pragma once

#include <astia/common.hpp>

// The two cascaded 8259 PICs, shared by every x86 port.
//
// Remapped so IRQ0..15 arrive as vectors [irq_base, irq_base+16) - the
// BIOS-era values collide with CPU exceptions 0..15.  Remap leaves every line
// masked; each driver unmasks its own line.  The arch headers alias this
// namespace into their own (astia::arch::<arch>::pic), so callers are
// unchanged.

namespace astia::arch::x86::pic {
    inline constexpr u16 irq_base         = 0x20;
    inline constexpr u8  slave_irq_offset = 8;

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
} // namespace astia::arch::x86::pic
