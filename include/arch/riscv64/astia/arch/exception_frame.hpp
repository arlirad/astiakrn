#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv64 {
    /// S-mode trap-entry frame.  src/arch/riscv64/exception.S owns this
    /// layout: x[0] is the zero slot, x[1..31] the integer registers, then
    /// the supervisor CSRs captured on entry.
    struct exception_frame {
        u64 x[32];
        u64 sepc;
        u64 sstatus;
        u64 scause;
        u64 stval;
        u64 f[32];
        u64 fcsr;
        u64 reserved;
    };

    inline constexpr u64 exception_frame_gpr_count      = 32;
    inline constexpr u64 exception_frame_sepc_offset    = 0x100;
    inline constexpr u64 exception_frame_sstatus_offset = 0x108;
    inline constexpr u64 exception_frame_scause_offset  = 0x110;
    inline constexpr u64 exception_frame_stval_offset   = 0x118;
    inline constexpr u64 exception_frame_fp_offset      = 0x120;
    inline constexpr u64 exception_frame_fcsr_offset    = 0x220;
    inline constexpr u64 exception_frame_size           = 0x230;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(__builtin_offsetof(exception_frame, x) == 0x000);
    static_assert(__builtin_offsetof(exception_frame, sepc) ==
                  exception_frame_sepc_offset);
    static_assert(__builtin_offsetof(exception_frame, sstatus) ==
                  exception_frame_sstatus_offset);
    static_assert(__builtin_offsetof(exception_frame, scause) ==
                  exception_frame_scause_offset);
    static_assert(__builtin_offsetof(exception_frame, stval) ==
                  exception_frame_stval_offset);
    static_assert(__builtin_offsetof(exception_frame, f) == exception_frame_fp_offset);
    static_assert(__builtin_offsetof(exception_frame, fcsr) ==
                  exception_frame_fcsr_offset);
    static_assert(__builtin_offsetof(exception_frame, reserved) == 0x228);
    static_assert(alignof(exception_frame) == 8);
    static_assert(exception_frame_size % 16 == 0);
} // namespace astia::arch::riscv64
