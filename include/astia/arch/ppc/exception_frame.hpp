#pragma once

#include <astia/common.hpp>

// Book E (e500) exception frame built by src/arch/ppc/vectors.S.  It lives in
// the generic include tree so both the bring-up stage and the generic kernel
// overlay describe the same layout.

namespace astia::arch::ppc {
    /// Which save/restore register pair the vector captured.  The restore
    /// path selects rfi, rfci or rfmci (or the SRR copy of the machine-check
    /// image when rfmci is unavailable) from it (see vectors.S).
    enum class return_register : u32 {
        srr   = 0, ///< SRR0/SRR1: noncritical interrupts, rfi.
        csrr  = 1, ///< CSRR0/CSRR1: critical, watchdog and e500 debug, rfci.
        mcsrr = 2, ///< MCSRR0/MCSRR1: machine check, rfmci or the SRR fallback.
    };

    /// Register image built by vectors.S.  Field order and size must match the
    /// offsets in that file.
    ///
    /// The first two words are the PowerPC linkage area: a callee stores its
    /// caller's LR at offset 4 of the caller's frame, so the dispatcher call
    /// from the common path writes there.  srr0/srr1 hold the interrupted
    /// return address and MSR from whichever pair the interrupt class uses
    /// (SRR, CSRR or MCSRR, recorded in return_kind): a preempted thread may
    /// switch away inside the handler and must resume with its own return
    /// state, not whichever thread ran meanwhile.
    struct exception_frame {
        u32 link[2]; ///< 0 back chain, 4 callee LR save.
        u32 interrupted_stack;
        u32 gpr0;
        u32 exception;
        u32 cr;
        u32 lr;
        u32 xer;
        u32 gpr2;
        u32 gpr3;
        u32 gpr4;
        u32 gpr5;
        u32 gpr6;
        u32 gpr7;
        u32 gpr8;
        u32 gpr9;
        u32 gpr10;
        u32 gpr11;
        u32 gpr12;
        u32 srr0; ///< Return address (SRR0, CSRR0 or MCSRR0).
        u32 srr1; ///< MSR image (SRR1, CSRR1 or MCSRR1).
        u32 ctr;
        u32 gpr13;       ///< ppc32 thread pointer (TLS).
        u32 return_kind; ///< return_register value; selects the return instruction.
    };

    inline constexpr u32 exception_frame_size = 96;

    // FRAME_* in src/arch/ppc/vectors.S addresses this frame word by word
    // after `stwu %r1, -ASTIA_FRAME_SIZE(%r1)`; those .set constants are the
    // ABI.  Pin every slot numerically so a field insert or reorder cannot
    // leave the vector storing a register into the wrong word.
    //   FRAME_SP=8 FRAME_R0=12 FRAME_EXC=16 FRAME_CR=20 FRAME_LR=24
    //   FRAME_XER=28 FRAME_GPR2=32 FRAME_GPR3=36 FRAME_GPR12=72
    //   FRAME_SRR0=76 FRAME_SRR1=80 FRAME_CTR=84 FRAME_R13=88 FRAME_RET=92
    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);
    static_assert(__builtin_offsetof(exception_frame, link[0]) == 0);
    static_assert(__builtin_offsetof(exception_frame, link[1]) == 4);
    static_assert(__builtin_offsetof(exception_frame, interrupted_stack) == 8);
    static_assert(__builtin_offsetof(exception_frame, gpr0) == 12);
    static_assert(__builtin_offsetof(exception_frame, exception) == 16);
    static_assert(__builtin_offsetof(exception_frame, cr) == 20);
    static_assert(__builtin_offsetof(exception_frame, lr) == 24);
    static_assert(__builtin_offsetof(exception_frame, xer) == 28);
    static_assert(__builtin_offsetof(exception_frame, gpr2) == 32);
    static_assert(__builtin_offsetof(exception_frame, gpr3) == 36);
    static_assert(__builtin_offsetof(exception_frame, gpr12) == 72);
    static_assert(__builtin_offsetof(exception_frame, srr0) == 76);
    static_assert(__builtin_offsetof(exception_frame, srr1) == 80);
    static_assert(__builtin_offsetof(exception_frame, ctr) == 84);
    static_assert(__builtin_offsetof(exception_frame, gpr13) == 88);
    static_assert(__builtin_offsetof(exception_frame, return_kind) == 92);
} // namespace astia::arch::ppc
