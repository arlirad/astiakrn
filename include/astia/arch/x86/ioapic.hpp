#pragma once

#include <astia/common.hpp>

// Register-level IOAPIC protocol shared by every x86 port.
//
// The IOAPIC is a pair of memory-mapped registers (an index register and a
// data window) that x86_64 and i686 program identically: the *mapping* of the
// MMIO window is arch policy (x86_64 goes through hw::mmio_mapping, i686
// through its identity map), so it stays on the arch side.  What lives here is
// the part that must not be copied: the register protocol and the encoding of
// a redirection entry.

namespace astia::arch::x86 {
    // Offsets inside the IOAPIC MMIO window.
    inline constexpr u32 ioapic_selector     = 0x00;
    inline constexpr u32 ioapic_window       = 0x10;
    inline constexpr u32 ioapic_id_register  = 0x00;
    inline constexpr u32 ioapic_version      = 0x01;
    inline constexpr u32 ioapic_redirection  = 0x10;
    inline constexpr u32 ioapic_window_bytes = 0x20;

    /// Conventional physical address of the first IOAPIC (0xFEC00000).
    inline constexpr u64 ioapic_fallback_base = 0xFEC00000;

    /// One redirection-table entry: the 64-bit value split into its two
    /// 32-bit halves, written to consecutive registers.
    struct redirection_entry {
        u32 low;
        u32 high;
    };

    /// Fixed-delivery, physical-destination redirection entry.  PCI INTx
    /// lines are level-triggered active-low; `masked` keeps the line quiet
    /// until the driver is ready.
    constexpr redirection_entry fixed_redirection(u8 vector, u8 destination,
                                                  bool level_triggered = false,
                                                  bool active_low      = false,
                                                  bool masked          = false) {
        u32 low  = static_cast<u32>(vector);
        u32 high = static_cast<u32>(destination) << 24;

        if (level_triggered)
            low |= 1u << 15;

        if (active_low)
            low |= 1u << 13;

        if (masked)
            low |= 1u << 16;

        return {low, high};
    }

    u32  ioapic_read(volatile u8* base, u32 reg);
    void ioapic_write(volatile u8* base, u32 reg, u32 value);

    /// Number of redirection entries this IOAPIC implements (version
    /// register's high byte + 1).
    u32 ioapic_redirection_count(volatile u8* base);

    /// Program one redirection entry.  False when `base` is null or `gsi` is
    /// out of range for this IOAPIC.
    bool ioapic_route(volatile u8* base, u32 gsi, redirection_entry entry);
} // namespace astia::arch::x86
