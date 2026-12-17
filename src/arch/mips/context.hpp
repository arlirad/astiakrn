#pragma once

#include <astia/common.hpp>

// MIPS32 O32 kernel execution context.
//
// The saved set is the O32 callee-saved register subset (s0-s7, fp, sp, ra,
// gp) plus the multiply/divide result registers hi/lo, which a context switch
// in the middle of a 64-bit division must preserve.  Caller-saved registers
// (t0-t9, a0-a3, v0/v1, at) do not survive a normal call and are therefore
// not part of a cooperative switch.
namespace astia::arch {
    struct context {
        u64 s0;
        u64 s1;
        u64 s2;
        u64 s3;
        u64 s4;
        u64 s5;
        u64 s6;
        u64 s7;
        u64 fp;
        u64 sp;
        u64 ra;
        u64 gp;
        u64 hi;
        u64 lo;
    };

    static_assert(sizeof(context) == 112);
    static_assert(__builtin_offsetof(context, s0) == 0);
    static_assert(__builtin_offsetof(context, s1) == 8);
    static_assert(__builtin_offsetof(context, s2) == 16);
    static_assert(__builtin_offsetof(context, s3) == 24);
    static_assert(__builtin_offsetof(context, s4) == 32);
    static_assert(__builtin_offsetof(context, s5) == 40);
    static_assert(__builtin_offsetof(context, s6) == 48);
    static_assert(__builtin_offsetof(context, s7) == 56);
    static_assert(__builtin_offsetof(context, fp) == 64);
    static_assert(__builtin_offsetof(context, sp) == 72);
    static_assert(__builtin_offsetof(context, ra) == 80);
    static_assert(__builtin_offsetof(context, gp) == 88);
    static_assert(__builtin_offsetof(context, hi) == 96);
    static_assert(__builtin_offsetof(context, lo) == 104);

    /// Switch from `old_context` to `next_context`.  Declared here instead of
    /// pulling in <astia/arch/context.hpp>: the generic header adds the
    /// user-context surface the freestanding port does not need.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
