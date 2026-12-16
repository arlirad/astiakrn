#pragma once

#include <astia/common.hpp>

// SPARC V8 kernel execution context.
//
// The saved set is the register-window image a cooperative switch must carry:
// the stack pointer (%o6), the return address (%o7), PSR (CWP, ET, PIL and the
// condition codes) and the callee-saved %l0-%l7 / %i0-%i7 of the current
// window.  The switch is a leaf routine, so it runs in the caller's window and
// saves exactly that window; flushing the whole register ring to the stack
// before a switch is a later milestone (the ring depth is bounded by the
// trap-path rules documented in docs/sparc-sun4m-boot.md).
namespace astia::arch {
    struct context {
        u32 sp;   ///< Saved %o6.
        u32 o7;   ///< Saved return address (%o7 of the caller).
        u32 psr;  ///< Saved PSR.
        u32 l[8]; ///< %l0-%l7.
        u32 i[8]; ///< %i0-%i7.
        u32 tp;   ///< Thread pointer (%g7).
    };

    static_assert(sizeof(context) == 80);
    static_assert(__builtin_offsetof(context, psr) == 8);
    static_assert(__builtin_offsetof(context, l) == 12);
    static_assert(__builtin_offsetof(context, i) == 44);

    /// Switch from `old_context` to `next_context`.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
