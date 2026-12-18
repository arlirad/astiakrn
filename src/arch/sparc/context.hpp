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
//
// The spill area replaces the per-window stack frames as the memory home of
// spilled windows: ring 3 owns its %sp and the window words stored there, so a
// spill through [%sp] is a kernel write to a user-chosen address and a fill
// through [%sp] is a kernel read of user memory into the register file.  Every
// spilled window image goes to this kernel-owned LIFO instead, and a fill pops
// it back.  `depth` is the incarnation count of its window: a window can be
// spilled again before its next fill when the ring wraps inside one C call
// chain, and each incarnation keeps its own image.
namespace astia::arch {
    /// Images kept per window.  The live count is bounded by the deepest C
    /// call chain divided by the eight windows, plus one per nested trap;
    /// overflow is a loud fatal report, never silent corruption.
    inline constexpr u32 window_spill_capacity = 63;

    /// One window's spill LIFO, laid out so the window's slot is a power-of-two
    /// stride from the state base: depth at +0, images at +0x40 (63 images
    /// fill the remaining 4096 - 64 bytes).
    struct spill_slot {
        u32 depth;                            ///< Live incarnations of this window.
        u32 reserved[15];                     ///< Keeps images at +0x40.
        u32 image[window_spill_capacity][16]; ///< %l0-%l7 at +0, %i0-%i7 at +0x20.
    };

    static_assert(sizeof(spill_slot) == 4096);
    static_assert(__builtin_offsetof(spill_slot, image) == 0x40);

    struct alignas(8) context {
        u32 sp;          ///< Saved %o6 of the current window.
        u32 o7;          ///< Saved return address (%o7 of the current window).
        u32 psr;         ///< Saved PSR (CWP selects the current window).
        u32 l[8];        ///< Current window %l0-%l7.
        u32 i[8];        ///< Current window %i0-%i7.
        u32 tp;          ///< Thread pointer (%g7).
        u32 wim;         ///< Window invalid mask of the saved ring.
        u32 ring_saved;  ///< Nonzero once `ring` holds a captured ring.
        u32 ring[8][16]; ///< Per window: %l0-%l7 at +0, %i0-%i7 at +0x20.

        /// Kernel-owned spill area, one LIFO per window.  The active state is
        /// one of these (or the boot scratch); the handlers reach it through
        /// `active_spill_state`.
        spill_slot spill[8];

        /// Dedicated trap C stack (top address) and its nesting depth.  The
        /// dispatch never runs on the interrupted stack, so a thread that
        /// exits inside a trap keeps its levels to itself: the stack belongs
        /// to this context and dies with it.  context.S saves and loads both
        /// fields with the running thread.
        u32 trap_stack_top;
        u32 trap_depth;
    };

    static_assert(sizeof(context) == 600 + 8 * sizeof(spill_slot) + 8);
    static_assert(__builtin_offsetof(context, psr) == 8);
    static_assert(__builtin_offsetof(context, l) == 12);
    static_assert(__builtin_offsetof(context, i) == 44);
    static_assert(__builtin_offsetof(context, tp) == 76);
    static_assert(__builtin_offsetof(context, wim) == 80);
    static_assert(__builtin_offsetof(context, ring_saved) == 84);
    static_assert(__builtin_offsetof(context, ring) == 88);
    static_assert(__builtin_offsetof(context, spill) == 600);
    static_assert(__builtin_offsetof(context, trap_stack_top) == 600 + 8 * sizeof(spill_slot));
    static_assert(__builtin_offsetof(context, trap_depth) ==
                  600 + 8 * sizeof(spill_slot) + 4);

    /// Trap stack geometry.  trap.S keeps the same numbers as assembly
    /// constants (TRAP_SLICE_SHIFT and TRAP_MAX_NEST): one 16 KiB slice per
    /// nesting level, three levels.
    inline constexpr u32 trap_slice_bytes = 0x4000;
    inline constexpr u32 trap_max_nest    = 3;

    /// Switch from `old_context` to `next_context`.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
