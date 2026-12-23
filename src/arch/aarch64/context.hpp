#pragma once

#include <astia/common.hpp>

// AArch64 kernel execution context for the boot-CPU scheduler stage.
//
// The saved set is the AAPCS64 callee-saved general-register subset
// (x19-x28, x29/FP, x30/LR) plus the stack pointer and PSTATE.DAIF, following
// Arm DDI 0487: only callee-saved registers survive a normal call, so a
// cooperative switch only has to preserve those.
//
// The FPSIMD file is different: the kernel itself is -mgeneral-regs-only and
// never executes an FP/SIMD instruction, but CPACR_EL1.FPEN lets EL0 use it,
// so the live q0-q31/fpsr/fpcr at a preemption belong to the user thread
// being switched out.  The switch therefore carries the whole file (plus the
// control registers), and fork snapshots the parent's live file into the
// child context.
namespace astia::arch {
    struct context {
        u64 x19;
        u64 x20;
        u64 x21;
        u64 x22;
        u64 x23;
        u64 x24;
        u64 x25;
        u64 x26;
        u64 x27;
        u64 x28;
        u64 fp;
        u64 lr;
        u64 sp;
        u64 daif;
        /// Thread pointer (TPIDR_EL0).  The kernel does not use it; it belongs
        /// to the user thread and must follow the context across a switch.
        u64 tpidr;
        /// q0-q31, two doublewords per register (16-byte aligned for stp q).
        alignas(16) u64 fpsimd[64];
        /// Floating-point status and control registers.
        u64 fpsr;
        u64 fpcr;
    };

    /// Snapshot the live FPSIMD file into `value`.  Called by
    /// context_prepare_fork while the parent's user state is still live; the
    /// helper stores q0-q31/fpsr/fpcr and modifies no register.
    extern "C" void astia_aarch64_context_snapshot_fp(context* value);

    /// Store the live FPSIMD file into the signal-context FPSIMD block
    /// (layout pinned in generic_support.cpp and signal_context.h).
    extern "C" void astia_aarch64_capture_signal_fp(void* context);

    // Pinned against context.S (CONTEXT_*): the switch stores and loads
    // this layout, so a field move must fail the build, not drift.
    static_assert(sizeof(context) == 656);
    static_assert(__builtin_offsetof(context, x19) == 0);
    static_assert(__builtin_offsetof(context, x20) == 8);
    static_assert(__builtin_offsetof(context, x21) == 16);
    static_assert(__builtin_offsetof(context, x22) == 24);
    static_assert(__builtin_offsetof(context, x23) == 32);
    static_assert(__builtin_offsetof(context, x24) == 40);
    static_assert(__builtin_offsetof(context, x25) == 48);
    static_assert(__builtin_offsetof(context, x26) == 56);
    static_assert(__builtin_offsetof(context, x27) == 64);
    static_assert(__builtin_offsetof(context, x28) == 72);
    static_assert(__builtin_offsetof(context, fp) == 80);
    static_assert(__builtin_offsetof(context, lr) == 88);
    static_assert(__builtin_offsetof(context, sp) == 96);
    static_assert(__builtin_offsetof(context, daif) == 104);
    static_assert(__builtin_offsetof(context, tpidr) == 112);
    static_assert(__builtin_offsetof(context, fpsimd) == 128);
    static_assert(__builtin_offsetof(context, fpsr) == 640);
    static_assert(__builtin_offsetof(context, fpcr) == 648);

    /// Switch from `old_context` to `next_context`.  Declared here instead
    /// of pulling in <astia/arch/context.hpp>: the generic header adds the
    /// user-context surface and a <concepts> dependency the freestanding
    /// AArch64 port does not need.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    /// The context starts with DAIF masked; the scheduler opens the gate
    /// when the new context is first selected.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
