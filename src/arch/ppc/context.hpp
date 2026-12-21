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

    // Pinned against src/arch/ppc/context.S: its CONTEXT_* constants and the
    // stw/lwz pairs spell the layout out in hex (0x00 r14 .. 0x44 r31,
    // 0x48 SP, 0x4c r2, 0x50 LR, 0x54 CR, 0x58 MSR, 0x5c SRR0, 0x60 SRR1,
    // 0x64 r13).  A field inserted here without updating that file would make
    // context_switch save/restore the wrong register.
    static_assert(sizeof(context) == 104);
    static_assert(__builtin_offsetof(context, gpr[0]) == 0);   // stw %r14, 0x00
    static_assert(__builtin_offsetof(context, gpr[17]) == 68); // stw %r31, 0x44
    static_assert(__builtin_offsetof(context, sp) == 72);      // CONTEXT_SP 0x48
    static_assert(__builtin_offsetof(context, toc) == 76);     // CONTEXT_TOC 0x4c
    static_assert(__builtin_offsetof(context, lr) == 80);      // CONTEXT_LR 0x50
    static_assert(__builtin_offsetof(context, cr) == 84);      // CONTEXT_CR 0x54
    static_assert(__builtin_offsetof(context, msr) == 88);     // CONTEXT_MSR 0x58
    static_assert(__builtin_offsetof(context, srr0) == 92);    // 0x5c
    static_assert(__builtin_offsetof(context, srr1) == 96);    // 0x60
    static_assert(__builtin_offsetof(context, tls) == 100);    // CONTEXT_TLS 0x64

    extern "C" void context_switch(context* old_context, const context* next_context);

    /// The ppc32 ABI linkage area a callee may use at its caller's stack
    /// pointer: back chain, LR save, CR save and a reserved word.
    inline constexpr u32 kernel_linkage_bytes = 16;

    /// Stack pointer a fresh kernel context must enter with.  The bootstrap
    /// calls the C start hook, so the callee's prologue owns the caller's
    /// linkage area and saves LR at 4(r1).  Entering at the exact stack top
    /// would put that save into the next heap block's header.
    constexpr u32 kernel_entry_stack_pointer(u32 stack_top) {
        return stack_top - kernel_linkage_bytes;
    }

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
