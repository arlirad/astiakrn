#pragma once

#include <astia/common.hpp>

// MIPS64 (n64 ABI) kernel execution context for the boot-CPU scheduler stage.
//
// The saved set is the n64 callee-saved register subset (s0-s7, fp/s8, ra, sp)
// plus CP0 Status, the HI/LO multiplier pair and the CP1 register file (the
// 32 n64 FPRs and FCSR).  HI/LO are caller-saved by the ABI, but saving them
// keeps a switch taken from an exception path (where a division may be in
// flight) safe as well.  The kernel itself is soft-float; the CP1 half is the
// user's hard-float state, saved eagerly on every switch.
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
        u64 ra;
        u64 sp;
        u64 status;
        u64 hi;
        u64 lo;
        u64 userlocal;  ///< CP0 UserLocal (the TLS thread pointer).
        u64 epc;        ///< CP0 EPC of the suspended exception context.
        u64 cause;      ///< CP0 Cause (software bits and pending snapshot).
        u64 errorepc;   ///< CP0 ErrorEPC.
        u64 gp;         ///< Global pointer (callee-saved, constant in this kernel).
        u32 trap_depth; ///< Trap nesting this thread is suspended in.
        u32 reserved;
        /// Diagnostic only: the stack top when the trap was entered.  Never
        /// used to restore the trap path (the scheduler publishes the stack).
        u64 trap_stack;
        /// CP1 register file: the n64 user FPU state (32 x 64-bit FPRs) plus
        /// FCSR.  Saved eagerly on every switch; the kernel itself is
        /// soft-float and never touches these.
        u64 f[32];
        u32 fcsr;
        u32 reserved_fp;
    };

    static_assert(sizeof(context) == 432);
    static_assert(__builtin_offsetof(context, fp) == 64);
    static_assert(__builtin_offsetof(context, ra) == 72);
    static_assert(__builtin_offsetof(context, sp) == 80);
    static_assert(__builtin_offsetof(context, status) == 88);
    static_assert(__builtin_offsetof(context, hi) == 96);
    static_assert(__builtin_offsetof(context, lo) == 104);
    static_assert(__builtin_offsetof(context, userlocal) == 112);
    static_assert(__builtin_offsetof(context, epc) == 120);
    static_assert(__builtin_offsetof(context, cause) == 128);
    static_assert(__builtin_offsetof(context, errorepc) == 136);
    static_assert(__builtin_offsetof(context, gp) == 144);
    static_assert(__builtin_offsetof(context, trap_depth) == 152);
    static_assert(__builtin_offsetof(context, trap_stack) == 160);
    static_assert(__builtin_offsetof(context, f) == 168);
    static_assert(__builtin_offsetof(context, fcsr) == 424);

    /// 1 when the CPU has a CP1 unit: the switch saves and restores the FP
    /// register file only then (set from Config1.FP at boot).
    extern "C" u32 astia_mips64_fpu_present;

    /// Switch from `old_context` to `next_context`.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Snapshot the live CP1 register file into `value` (fork path).
    extern "C" void context_save_fp(context* value);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.  The
    /// context starts with interrupts masked; the entry point opens the gate
    /// when it is ready.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);

    /// Mark a context that will never resume (a thread that finished inside a
    /// trap): its saved trap depth is abandoned, so the stack-lifetime assert
    /// in context_destroy stays meaningful for resumable contexts.
    void context_abandon(context* value);
} // namespace astia::arch
