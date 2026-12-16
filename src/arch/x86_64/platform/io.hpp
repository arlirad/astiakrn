#pragma once

#include <astia/arch/io.hpp>
#include <astia/common.hpp>
#include <astia/dev/capabilities.hpp>

#include <astia/arch/x86/io.hpp>
#include <astia/arch/x86/msr.hpp>

// Port I/O and MSR primitives shared by the x86_64 device drivers (pic, pit,
// lapic).  The raw port instructions and the MSR accessors live once in
// src/arch/x86-common; this header re-exports them under the x86_64 spelling.

namespace astia::arch::x86_64 {
    using x86::inb;
    using x86::inl;
    using x86::inw;
    using x86::io_wait;
    using x86::outb;
    using x86::outl;
    using x86::outw;
    using x86::rdmsr;
    using x86::wrmsr;
} // namespace astia::arch::x86_64

namespace astia::arch::x86_64 {
    inline u8 pio_read8(void*, u16 port) {
        return inb(port);
    }

    inline u16 pio_read16(void*, u16 port) {
        return inw(port);
    }

    inline u32 pio_read32(void*, u16 port) {
        return inl(port);
    }

    inline void pio_write8(void*, u16 port, u8 value) {
        outb(port, value);
    }

    inline void pio_write16(void*, u16 port, u16 value) {
        outw(port, value);
    }

    inline void pio_write32(void*, u16 port, u32 value) {
        outl(port, value);
    }

    extern dev::pio_bus& device_pio;
} // namespace astia::arch::x86_64

namespace astia::arch {
    inline u8 pio::read8(u16 port) {
        return x86_64::device_pio.read8(port).value_or(0);
    }

    inline u16 pio::read16(u16 port) {
        return x86_64::device_pio.read16(port).value_or(0);
    }

    inline u32 pio::read32(u16 port) {
        return x86_64::device_pio.read32(port).value_or(0);
    }

    inline void pio::write8(u16 port, u8 value) {
        (void) x86_64::device_pio.write8(port, value);
    }

    inline void pio::write16(u16 port, u16 value) {
        (void) x86_64::device_pio.write16(port, value);
    }

    inline void pio::write32(u16 port, u32 value) {
        (void) x86_64::device_pio.write32(port, value);
    }
} // namespace astia::arch
