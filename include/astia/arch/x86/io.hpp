#pragma once

#include <astia/common.hpp>

// Raw port I/O shared by the x86 ports.  Header-only: each primitive is one
// instruction, and it is identical on i686 and x86_64.  Arch headers re-export
// these into their own namespace so driver code keeps its short names.

namespace astia::arch::x86 {
    inline void outb(u16 port, u8 value) {
        asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
    }

    inline u8 inb(u16 port) {
        u8 value = 0;

        asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");

        return value;
    }

    inline void outw(u16 port, u16 value) {
        asm volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
    }

    inline u16 inw(u16 port) {
        u16 value = 0;

        asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");

        return value;
    }

    inline void outl(u16 port, u32 value) {
        asm volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
    }

    inline u32 inl(u16 port) {
        u32 value = 0;

        asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");

        return value;
    }

    /// I/O wait: a write to the unused POST diagnostic port gives slow ISA
    /// devices time to see the previous command.
    inline void io_wait() {
        outb(0x80, 0);
    }
} // namespace astia::arch::x86
