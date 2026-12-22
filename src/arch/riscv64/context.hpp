#pragma once

#include <astia/common.hpp>

// RISC-V kernel execution context for the generic scheduler.
//
// The scheduler context is kernel-only and therefore contains the
// callee-saved integer subset. User FP state is captured in trap frames
// and copied into user_image for fork/signal handling. tp is deliberately
// absent: in S-mode it is this hart's per-CPU index, not thread state, and
// a thread's user thread pointer travels in its trap frame, user image and
// the s4 staging register (see context.S).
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
    };

    static_assert(sizeof(context) == 14 * sizeof(u64));
    static_assert(__builtin_offsetof(context, ra) == 0);
    static_assert(__builtin_offsetof(context, sp) == 8);
    static_assert(__builtin_offsetof(context, s0) == 16);
    static_assert(__builtin_offsetof(context, s1) == 24);
    static_assert(__builtin_offsetof(context, s2) == 32);
    static_assert(__builtin_offsetof(context, s3) == 40);
    static_assert(__builtin_offsetof(context, s4) == 48);
    static_assert(__builtin_offsetof(context, s5) == 56);
    static_assert(__builtin_offsetof(context, s6) == 64);
    static_assert(__builtin_offsetof(context, s7) == 72);
    static_assert(__builtin_offsetof(context, s8) == 80);
    static_assert(__builtin_offsetof(context, s9) == 88);
    static_assert(__builtin_offsetof(context, s10) == 96);
    static_assert(__builtin_offsetof(context, s11) == 104);

    /// Resumable user image stored inside arch::user_context. The first 25
    /// words mirror syscall_return; the FP tail preserves a forked caller.
    struct user_image {
        u64 mode;
        u64 a[6];
        u64 sepc;
        u64 sstatus;
        u64 sp;
        u64 callee[12];
        u64 ra;
        u64 tp;
        u64 gp;
        u64 f[32];
        u64 fcsr;
    };

    static_assert(sizeof(user_image) == 58 * sizeof(u64));
    static_assert(sizeof(user_image) <= 512);
    static_assert(__builtin_offsetof(user_image, mode) == 0);
    static_assert(__builtin_offsetof(user_image, a) == 8);
    static_assert(__builtin_offsetof(user_image, sepc) == 56);
    static_assert(__builtin_offsetof(user_image, sstatus) == 64);
    static_assert(__builtin_offsetof(user_image, sp) == 72);
    static_assert(__builtin_offsetof(user_image, callee) == 80);
    static_assert(__builtin_offsetof(user_image, ra) == 176);
    static_assert(__builtin_offsetof(user_image, tp) == 184);
    static_assert(__builtin_offsetof(user_image, gp) == 192);
    static_assert(__builtin_offsetof(user_image, f) == 200);
    static_assert(__builtin_offsetof(user_image, fcsr) == 456);
} // namespace astia::arch
