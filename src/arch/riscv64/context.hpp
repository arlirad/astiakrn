#pragma once

#include <astia/common.hpp>

// RISC-V kernel execution context for the generic scheduler.
//
// The saved set is the callee-saved integer subset of the RISC-V calling
// convention (s0-s11, ra, sp) plus the thread pointer.  Floating-point state
// is not part of the context: the kernel is integer-only.
namespace astia::arch {
    struct context {
        u64 ra;
        u64 sp;
        u64 s0;
        u64 s1;
        u64 s2;
        u64 s3;
        u64 s4;
        u64 s5;
        u64 s6;
        u64 s7;
        u64 s8;
        u64 s9;
        u64 s10;
        u64 s11;
        u64 tp;
    };

    static_assert(sizeof(context) == 15 * sizeof(u64));
    static_assert(__builtin_offsetof(context, sp) == 8);
    static_assert(__builtin_offsetof(context, tp) == 112);
} // namespace astia::arch
