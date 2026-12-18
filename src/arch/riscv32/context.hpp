#pragma once

#include <astia/common.hpp>

// RISC-V 32-bit kernel execution context for the generic scheduler.
//
// The saved set is the callee-saved integer subset of the RISC-V calling
// convention (s0-s11, ra, sp) plus the thread pointer.  Floating-point state
// is not part of the context: the kernel is integer-only.
namespace astia::arch {
    struct context {
        u32 ra;
        u32 sp;
        u32 s0;
        u32 s1;
        u32 s2;
        u32 s3;
        u32 s4;
        u32 s5;
        u32 s6;
        u32 s7;
        u32 s8;
        u32 s9;
        u32 s10;
        u32 s11;
        u32 tp;
        /// Nesting depth owned by this thread: context_switch saves the
        /// running value here and restores this thread's, so suspended trap
        /// frames stay charged to the stack that holds them (astiakrn#690).
        u32 trap_depth;
        /// Diagnostic only: the sscratch value at switch time.  It is never
        /// used to restore the trap path - a switch always runs inside a
        /// handler where sscratch is zero on both sides.
        u32 sscratch;
    };

    static_assert(sizeof(context) == 17 * sizeof(u32));
    static_assert(__builtin_offsetof(context, sp) == 4);
    static_assert(__builtin_offsetof(context, tp) == 56);
    static_assert(__builtin_offsetof(context, trap_depth) == 60);
    static_assert(__builtin_offsetof(context, sscratch) == 64);
} // namespace astia::arch
