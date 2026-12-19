#pragma once

#include <astia/common.hpp>

// ARMv7-A kernel context switching.  A context is the saved stack pointer
// plus the user thread pointer and the hardware floating-point file: the
// callee-saved integer registers and the return address live in the frame the
// stack pointer points at, saved by the switch routine, while TPIDRURO and
// the VFP/NEON registers are coprocessor state that no frame carries.
namespace astia::arch {
    /// VFP/NEON register file as context.S saves it: FPSCR followed by
    /// d0-d31, each double as its two 32-bit halves in little-endian order
    /// (dN = { d[2N], d[2N + 1] }).  Kept in words so the area only needs
    /// 4-byte alignment, which is all VLDM/VSTM require.
    struct vfp_state {
        u32 fpscr = 0;
        u32 d[64] = {};
    };

    struct context {
        u32 sp = 0;
        /// TPIDRURO (user TLS thread pointer) at the last switch out of this
        /// context.  The kernel never uses it; it belongs to the user thread
        /// and must follow the context across a switch.
        u32 tpidr = 0;
        /// The banked USR/SYS sp and lr while this thread is switched out.
        /// The exception frame cannot carry them (they are banked, not part
        /// of the shared register file), so an IRQ that preempts user mode
        /// and reschedules must stash them here and install them again on
        /// resume: every path back to user mode has to set the bank itself.
        u32 user_sp = 0;
        u32 user_lr = 0;
        /// Hardware floating-point state at the last switch out of this
        /// context.  Saved eagerly: every switch moves the whole file, so a
        /// thread may use VFP/NEON without the kernel tracking an owner.
        vfp_state vfp;
    };

    // The switch asm (context.S) addresses these fields by literal offset:
    // it stores the outgoing sp at [r0], TPIDRURO at [r0, #4], FPSCR at
    // [r0, #16] and d0-d31 from [r0, #20], and loads the incoming fields
    // from the same places in [r1].  The bank helpers and the fork frame
    // builder in context.cpp use the rest.  Pin every field so a reorder
    // cannot silently corrupt a switched thread - the same class of drift as
    // the signal restorer's context offset and the cmsghdr ABI.
    static_assert(__builtin_offsetof(context, sp) == 0);
    static_assert(__builtin_offsetof(context, tpidr) == sizeof(u32));
    static_assert(__builtin_offsetof(context, user_sp) == 2 * sizeof(u32));
    static_assert(__builtin_offsetof(context, user_lr) == 3 * sizeof(u32));
    static_assert(__builtin_offsetof(context, vfp) == 4 * sizeof(u32));
    static_assert(__builtin_offsetof(context, vfp.fpscr) == 4 * sizeof(u32));
    static_assert(__builtin_offsetof(context, vfp.d) == 5 * sizeof(u32));
    static_assert(sizeof(vfp_state) == 65 * sizeof(u32));
    static_assert(sizeof(context) == 69 * sizeof(u32));

    /// Save/install the banked USR sp/lr around a context switch taken from
    /// supervisor mode (the IRQ exit path).  The SVC path writes the bank
    /// from its syscall image instead, so it does not use these.
    void context_save_user_bank(context* value);
    void context_restore_user_bank(context* value);
} // namespace astia::arch

namespace astia::arch::armv7 {
    using context       = astia::arch::context;
    using context_entry = void (*)(void* argument);

    /// Save the current context into `previous` and resume `next`.
    extern "C" void armv7_context_switch(context* previous, context* next);

    /// Move the live VFP/NEON file to/from `state`, which points at
    /// { u32 fpscr; u32 d[64]; } (the layout of arch::vfp_state and of the
    /// signal context's VFP area).  Only the low half is touched on a
    /// VFPv3-D16 core such as the Allwinner A10; the Cortex-A15 moves all
    /// 32 doubles.
    extern "C" void armv7_vfp_save(void* state);
    extern "C" void armv7_vfp_restore(const void* state);

    /// True when a VFP exception was pending (FPEXC.EX), clearing it so the
    /// thread can resume; the FPSCR exception flags stay for the handler.
    /// False is an ordinary undefined instruction (including VFP on a core
    /// where the unit is unavailable).  Called from the undefined vector.
    extern "C" bool armv7_vfp_take_exception();

    /// Entry trampolines restored as the link register of a fresh context.
    extern "C" void armv7_context_bootstrap();
    extern "C" void armv7_context_kernel_bootstrap();
    extern "C" void armv7_context_user_bootstrap();
    extern "C" void armv7_context_user_fork_bootstrap();

    /// Stage helper: enter `entry(argument)` on the stack ending at
    /// `stack_top` (8-byte aligned).
    bool context_prepare(context& value, void* stack_top, context_entry entry,
                         void* argument);
} // namespace astia::arch::armv7
