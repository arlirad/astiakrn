#pragma once

#include <astia/common.hpp>

// Descriptor constants and the 8-byte segment-descriptor encoding shared by
// the x86 ports.
//
// What is shared is what the hardware defines identically in 32- and 64-bit
// mode: selector layout for the ring-0 pair, the access-byte and flags bit
// fields, the IDT gate attribute bytes, and the encoding of a plain code/data
// descriptor.  What is *not* shared is deliberately left arch-side: the
// 16-byte long-mode IDT gate, the 16-byte TSS descriptor and the long-mode
// L/D flag choice (x86_64 sets L, i686 sets D/B).

namespace astia::arch::x86::descriptor {
    // Selectors: the ring-0 pair is laid out identically on both ports.
    inline constexpr u16 null_selector        = 0x00;
    inline constexpr u16 kernel_code_selector = 0x08;
    inline constexpr u16 kernel_data_selector = 0x10;

    // Access byte: P | DPL | S | type.
    inline constexpr u8 access_present    = 0x80;
    inline constexpr u8 access_code_data  = 0x10; // S=1: code/data (0 = system)
    inline constexpr u8 access_executable = 0x08;
    inline constexpr u8 access_rw         = 0x02; // read (code) / write (data)
    inline constexpr u8 access_accessed   = 0x01;

    constexpr u8 access_dpl(u8 ring) {
        return static_cast<u8>((ring & 3u) << 5);
    }

    inline constexpr u8 access_kernel_code = access_present | access_code_data |
                                            access_executable | access_rw;
    inline constexpr u8 access_kernel_data = access_present | access_code_data | access_rw;
    inline constexpr u8 access_user_code = access_present | access_dpl(3) |
                                          access_code_data | access_executable | access_rw;
    inline constexpr u8 access_user_data =
        access_present | access_dpl(3) | access_code_data | access_rw;

    // Flags nibble (granularity, operand size / long mode, available).
    inline constexpr u8 flags_granularity_4k = 0x8;
    inline constexpr u8 flags_operand_32     = 0x4; // D/B: 32-bit segment (i686)
    inline constexpr u8 flags_long_mode      = 0x2; // L: 64-bit code segment (x86_64)
    inline constexpr u8 flags_available      = 0x1;

    // IDT gate attribute bytes.  The byte is the same in both modes even
    // though the gate entry is 8 bytes on i686 and 16 on x86_64.
    inline constexpr u8 gate_32_interrupt      = 0x8E; // P, DPL0, interrupt gate
    inline constexpr u8 gate_32_trap           = 0x8F;
    inline constexpr u8 gate_32_interrupt_user = 0xEE; // P, DPL3
    inline constexpr u8 gate_64_interrupt      = 0x8E;
    inline constexpr u8 gate_64_trap           = 0x8F;
    inline constexpr u8 gate_64_interrupt_user = 0xEE;

    /// Encode one 8-byte code/data segment descriptor.  `flags` is the flags
    /// nibble (G/D-B/L/AVL), `access` the access byte.
    constexpr u64 segment(u32 base, u32 limit, u8 access, u8 flags) {
        const u64 limit_high = (static_cast<u64>(limit) >> 16) & 0xFull;

        return (static_cast<u64>(limit) & 0xFFFFull) |
               ((static_cast<u64>(base) & 0xFFFFFFull) << 16) |
               (static_cast<u64>(access) << 40) |
               ((limit_high | (static_cast<u64>(flags) << 4)) << 48) |
               ((static_cast<u64>(base) >> 24) << 56);
    }
} // namespace astia::arch::x86::descriptor
