#pragma once

#include <astia/arch/io.hpp>
#include <astia/arch/x86/io.hpp>
#include <astia/arch/x86/msr.hpp>
#include <astia/common.hpp>

// Port I/O primitives used by the i686 drivers (PIC, PIT, serial).  The raw
// instructions and the MSR accessors live once in src/arch/common/x86; this
// header re-exports them under the i686 spelling.

namespace astia::arch::i686 {
    using x86::inb;
    using x86::inl;
    using x86::inw;
    using x86::io_wait;
    using x86::outb;
    using x86::outl;
    using x86::outw;
    using x86::rdmsr;
    using x86::wrmsr;
} // namespace astia::arch::i686

// The public port-I/O front end (<astia/arch/io.hpp>): one implementation for
// every x86 port, backed by the instructions above.
namespace astia::arch {
    inline u8 pio::read8(u16 port) {
        return i686::inb(port);
    }

    inline u16 pio::read16(u16 port) {
        return i686::inw(port);
    }

    inline u32 pio::read32(u16 port) {
        return i686::inl(port);
    }

    inline void pio::write8(u16 port, u8 value) {
        i686::outb(port, value);
    }

    inline void pio::write16(u16 port, u16 value) {
        i686::outw(port, value);
    }

    inline void pio::write32(u16 port, u32 value) {
        i686::outl(port, value);
    }
} // namespace astia::arch
