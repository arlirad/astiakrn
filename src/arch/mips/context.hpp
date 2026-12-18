#pragma once

#include <astia/common.hpp>

// MIPS32 O32 kernel execution context.
//
// The saved set is the O32 callee-saved register subset (s0-s7, fp, sp, ra,
// gp) plus the multiply/divide result registers hi/lo, which a context switch
// in the middle of a 64-bit division must preserve.  Caller-saved registers
// (t0-t9, a0-a3, v0/v1, at) do not survive a normal call and are therefore
// not part of a cooperative switch.
//
// Every field is 32-bit: O32 GPRs are 32 bits wide, and on this big-endian
// target a 32-bit store into a u64 field would land in the low half at
// offset+4, which the assembly restore would read as the high half.
namespace astia::arch {
    struct context {
        u32 s0;
        u32 s1;
        u32 s2;
        u32 s3;
        u32 s4;
        u32 s5;
        u32 s6;
        u32 s7;
        u32 fp;
        u32 sp;
        u32 ra;
        u32 gp;
        u32 hi;
        u32 lo;
        /// CP0 UserLocal (the TLS thread pointer).  Not part of the switched
        /// set yet; it is the value execve installs before resuming.
        u32 userlocal;
        /// Exception nesting the thread is suspended in.  Saved and
        /// restored by context_switch so the exception vector knows a
        /// nested handler frame from a first-level user entry even across
        /// a switch inside a handler.
        u32 trap_depth;
    };

    static_assert(sizeof(context) == 64);
    static_assert(__builtin_offsetof(context, s0) == 0x00);
    static_assert(__builtin_offsetof(context, s1) == 0x04);
    static_assert(__builtin_offsetof(context, s2) == 0x08);
    static_assert(__builtin_offsetof(context, s3) == 0x0c);
    static_assert(__builtin_offsetof(context, s4) == 0x10);
    static_assert(__builtin_offsetof(context, s5) == 0x14);
    static_assert(__builtin_offsetof(context, s6) == 0x18);
    static_assert(__builtin_offsetof(context, s7) == 0x1c);
    static_assert(__builtin_offsetof(context, fp) == 0x20);
    static_assert(__builtin_offsetof(context, sp) == 0x24);
    static_assert(__builtin_offsetof(context, ra) == 0x28);
    static_assert(__builtin_offsetof(context, gp) == 0x2c);
    static_assert(__builtin_offsetof(context, hi) == 0x30);
    static_assert(__builtin_offsetof(context, lo) == 0x34);
    static_assert(__builtin_offsetof(context, userlocal) == 0x38);
    static_assert(__builtin_offsetof(context, trap_depth) == 0x3c);

    /// Switch from `old_context` to `next_context`.  Declared here instead of
    /// pulling in <astia/arch/context.hpp>: the generic header adds the
    /// user-context surface the freestanding port does not need.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
