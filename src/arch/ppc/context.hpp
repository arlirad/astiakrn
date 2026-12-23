#pragma once

#include <astia/common.hpp>

#include "msr.hpp"

// ppc32 kernel execution context.
//
// PowerPC's calling convention makes r14..r31, r1 (SP), r2, LR, CR and the
// MSR callee-visible across a normal call, so a cooperative switch saves
// exactly that set.  SRR0/SRR1 carry a user resume point for the fork path.
//
// The FPR file is part of the context too, but only when the saved MSR has
// MSR[FP] set: a context that never ran with FP enabled has no live FPR file,
// and on QEMU's ppce500 e500v2 CPU model (no classic FPR facility, PPC_FLOAT
// omitted) executing any stfd/lfd/mffs/mtfsf faults with HV_EMU even in
// supervisor mode.  context.S therefore guards every FP move on MSR[FP] of
// the saved image, and this port keeps MSR[FP] out of the user allowlist, so
// the guarded path is inert on e500v2.  It is written for FPR-capable e500
// cores (e500mc, real hardware) and cannot be exercised on e500v2.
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
        /// f0..f31, one doubleword each (stfd/lfd need 8-byte alignment).
        alignas(8) u64 fpr[32];
        /// FPSCR as mffs writes it into an FPR (the low 32 bits are the
        /// register; restored with mtfsf 255).
        u64 fpscr;
    };

    // Pinned against src/arch/ppc/context.S: its CONTEXT_* constants and the
    // stw/lwz pairs spell the layout out in hex (0x00 r14 .. 0x44 r31,
    // 0x48 SP, 0x4c r2, 0x50 LR, 0x54 CR, 0x58 MSR, 0x5c SRR0, 0x60 SRR1,
    // 0x64 r13, 0x68 f0 .. 0x160 f31, 0x168 FPSCR).  A field inserted here
    // without updating that file would make context_switch save/restore the
    // wrong register.
    static_assert(sizeof(context) == 368);
    static_assert(alignof(context) == 8);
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
    static_assert(__builtin_offsetof(context, fpr) == 104);    // CONTEXT_FPR 0x68
    static_assert(__builtin_offsetof(context, fpscr) == 360);  // CONTEXT_FPSCR 0x168

    // context.S spells MSR[FP] as a literal; msr.hpp owns it.
    static_assert(ppc::msr_floating_point == 0x00002000u);

    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Snapshot the caller's live FPR file into `value` when MSR[FP] is set
    /// in `guard_msr` (the saved user image being forked).  Called by
    /// context_prepare_fork; on e500v2 the guard is never true.  The helper
    /// enables MSR[FP] only around the stores and restores the live MSR.
    extern "C" void astia_ppc_context_snapshot_fp(context* value, u32 guard_msr);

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
