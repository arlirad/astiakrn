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
    // Kernel-owned register-window spill area (one per context).  The V9
    // spill/fill handlers must never touch the user's %sp: ring 3 owns it,
    // so a spill into [%sp] while privileged is a kernel write primitive.
    // One LIFO per window; the depth is the incarnation counter because the
    // ring can wrap and spill a window again before its next fill.
    inline constexpr u32 spill_windows  = 8;
    inline constexpr u32 spill_capacity = 16;

    struct spill_state {
        // Depth of each window's LIFO, indexed by CWP.
        u64 depth[spill_windows];
        // Window images: [CWP][depth][16], each image l0-l7 then i0-i7.
        u64 image[spill_windows][spill_capacity][16];
    };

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
        // Register-window images spilled while this context runs.
        spill_state spill;
    };

    static_assert(sizeof(context) == 51 * sizeof(u64) + sizeof(spill_state));

    /// Switch from `old_context` to `next_context`.  Defined in context.S.
    extern "C" void context_switch(context* old_context, const context* next_context);
} // namespace astia::arch
