#pragma once

#include <astia/common.hpp>

// SPARC64 cooperative kernel context.
//
// context_switch runs as a leaf on the caller's window: FLUSHW first spills
// every other window to its own stack, then the switch saves the one live
// window (the caller's) and loads the next thread's.  The remaining window
// state is rebuilt on demand by the fill handler, so the saved set is the
// window's callee-saved registers plus %sp and %o7.
namespace astia::arch {
    struct context {
        u64 sp;
        u64 pc;
        u64 l0, l1, l2, l3, l4, l5, l6, l7;
        u64 i0, i1, i2, i3, i4, i5, i6, i7;
        u64 tp; // Userspace thread pointer (%g7, TLS variant I).
        // Floating-point state: UltraSPARC-IIi has 32 double-precision
        // registers.  Nothing else saves them, so a thread switch would leak
        // one thread's FP values into the next.
        u64 f[32];
    };

    static_assert(sizeof(context) == 51 * sizeof(u64));

    /// Switch from `old_context` to `next_context`.  Defined in context.S.
    extern "C" void context_switch(context* old_context, const context* next_context);
} // namespace astia::arch
