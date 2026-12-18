#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv32 {
    /// S-mode trap-entry frame.  src/arch/riscv32/exception.S owns this
    /// layout: x[0] is the zero slot, x[1..31] the integer registers, then
    /// the supervisor CSRs captured on entry.  Every field is one XLEN word
    /// (32 bits on RV32).
    struct exception_frame {
        u32 x[32];
        u32 sepc;
        u32 sstatus;
        u32 scause;
        u32 stval;
    };

    inline constexpr u64 exception_frame_gpr_count      = 32;
    inline constexpr u64 exception_frame_sepc_offset    = 0x80;
    inline constexpr u64 exception_frame_sstatus_offset = 0x84;
    inline constexpr u64 exception_frame_scause_offset  = 0x88;
    inline constexpr u64 exception_frame_stval_offset   = 0x8c;
    inline constexpr u64 exception_frame_size           = 0x90;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);
    static_assert(exception_frame_size % 16 == 0);
} // namespace astia::arch::riscv32
