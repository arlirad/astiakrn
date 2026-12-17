#pragma once

#include <astia/common.hpp>

// ppc32 kernel execution context.
//
// PowerPC's calling convention makes r14..r31, r1 (SP), r2, LR, CR and the
// MSR callee-visible across a normal call, so a cooperative switch saves
// exactly that set.  SRR0/SRR1 carry a user resume point for the fork path.
namespace astia::arch {
    struct context {
        u32 gpr[18]; ///< r14..r31.
        u32 sp;
        u32 toc; ///< r2.
        u32 lr;
        u32 cr;
        u32 msr;
        u32 srr0;
        u32 srr1;
        u32 tls; ///< r13, the ppc32 thread pointer.
    };

    static_assert(sizeof(context) == 104);
    static_assert(__builtin_offsetof(context, sp) == 72);
    static_assert(__builtin_offsetof(context, toc) == 76);
    static_assert(__builtin_offsetof(context, lr) == 80);
    static_assert(__builtin_offsetof(context, cr) == 84);
    static_assert(__builtin_offsetof(context, msr) == 88);
    static_assert(__builtin_offsetof(context, srr0) == 92);
    static_assert(__builtin_offsetof(context, srr1) == 96);
    static_assert(__builtin_offsetof(context, tls) == 100);

    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
