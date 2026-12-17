#pragma once

#include <astia/common.hpp>

// SPARC V8 kernel execution context.
//
// A windowed switch must carry the whole register ring, not just the window
// the switch runs in: the ring is a CPU-wide resource, so after another
// thread (or a trap handler on top of it) has run, every caller window of
// this context holds someone else's registers.  WIM marks the spill boundary
// of this context's ring, and each window's spill area is addressed through
// its own %sp, which is the %i6 of the window above it - both are part of the
// per-window %l/%i image saved here.
//
// `ring_saved` distinguishes a context that has been switched out (full ring
// captured) from a freshly prepared one (only the fields below are set; the
// switch uses the single-window path).
namespace astia::arch {
    struct context {
        u32 sp;          ///< Saved %o6 of the current window.
        u32 o7;          ///< Saved return address (%o7 of the current window).
        u32 psr;         ///< Saved PSR (CWP selects the current window).
        u32 l[8];        ///< Current window %l0-%l7.
        u32 i[8];        ///< Current window %i0-%i7.
        u32 tp;          ///< Thread pointer (%g7).
        u32 wim;         ///< Window invalid mask of the saved ring.
        u32 ring_saved;  ///< Nonzero once `ring` holds a captured ring.
        u32 ring[8][16]; ///< Per window: %l0-%l7 at +0, %i0-%i7 at +0x20.
        u8  probe_padding[32768]; // TEMPORARY: size-sensitivity probe.
    };

    static_assert(sizeof(context) == 600 + 32768);
    static_assert(__builtin_offsetof(context, psr) == 8);
    static_assert(__builtin_offsetof(context, l) == 12);
    static_assert(__builtin_offsetof(context, i) == 44);
    static_assert(__builtin_offsetof(context, tp) == 76);
    static_assert(__builtin_offsetof(context, wim) == 80);
    static_assert(__builtin_offsetof(context, ring_saved) == 84);
    static_assert(__builtin_offsetof(context, ring) == 88);

    /// Switch from `old_context` to `next_context`.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
