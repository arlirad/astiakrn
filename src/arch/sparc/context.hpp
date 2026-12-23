#pragma once

#include <astia/common.hpp>

#include "context_registry.hpp"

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
    /// Images kept per window.  Ordinary ring-3 call depth is the bound
    /// (a 256 KiB user stack holds on the order of a thousand SAVEs, i.e.
    /// over a hundred spills per window); a ring that exceeds it is not
    /// allowed to power the machine off - see window_spill.inc.
    inline constexpr u32 window_spill_capacity = 127;

    /// One window's spill LIFO, laid out so the window's slot is a power-of-two
    /// stride from the state base: depth at +0, images at +0x40 (127 images
    /// fill the remaining 8192 - 64 bytes).
    struct spill_slot {
        u32 depth;                            ///< Live incarnations of this window.
        u32 reserved[15];                     ///< Keeps images at +0x40.
        u32 image[window_spill_capacity][16]; ///< %l0-%l7 at +0, %i0-%i7 at +0x20.
    };

    static_assert(sizeof(spill_slot) == 8192);
    static_assert(__builtin_offsetof(spill_slot, image) == 0x40);

    /// One thread's floating-point register file: %f0-%f31, the FSR and the
    /// FPRS.  `valid` distinguishes a saved image from a context that never
    /// executed floating point (whose file is zeroed on load instead of
    /// being handed another thread's registers).
    struct fpu_state {
        u32 regs[32]; ///< %f0-%f31, one word each.
        u32 fsr;      ///< Floating-point state register.
        u32 fprs;     ///< Floating-point register state.
        u32 valid;    ///< Nonzero once `regs`/`fsr`/`fprs` hold a live image.
    };

    static_assert(sizeof(fpu_state) == 140);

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

        /// User FPU state.  The microSPARC-II has a separate floating-point
        /// register file, so a context switch must carry it: context.S saves
        /// the live file into the outgoing context and loads the incoming
        /// one (zeroing it when `valid` is clear, so no process ever sees
        /// another one's registers).  A fork child inherits the live state
        /// captured by context_prepare_fork.
        ///
        /// Kept *before* the 64 KiB spill area: the V8 load/store
        /// displacement is a signed 13-bit immediate, and an offset past
        /// 0xfff is silently truncated by some assemblers instead of
        /// rejected.  The pin below enforces the reachable range.
        fpu_state fpu;

        /// Kernel-owned spill area, one LIFO per window.  The active state is
        /// one of these (or the boot scratch); the handlers reach it through
        /// `active_spill_state`.
        spill_slot spill[8];

        /// Dedicated trap C stack and its nesting depth.  The dispatch never
        /// runs on the interrupted stack, so a thread that exits inside a
        /// trap keeps its levels to itself: the stack belongs to this
        /// context and dies with it.  `trap_stack_base` and `trap_depth` are
        /// authoritative: context.S saves the depth on switch-out and
        /// rebuilds the live top on switch-in as
        /// `base + trap_max_nest * trap_slice_bytes` - the full top, because
        /// the frames of a suspended chain stay anchored at level offsets
        /// from it, so a resume at depth d must find level d-1 where the
        /// trap entry left it.  `trap_stack_top` is a diagnostic snapshot of
        /// the live top and is never used to restore the trap path; the live
        /// `astia_sparc_trap_stack_top` global itself is read by the fork
        /// user-entry trampoline.  `trap_stack_owned` says whether
        /// `context_destroy` may release `trap_stack_base` (the boot
        /// context's base is the static .bss stack and is never owned).
        ///
        /// `trap_abandon` marks a context that will never resume.  It is set
        /// by context_abandon() and honoured by context.S at switch-out: the
        /// outgoing context records depth 0 while the live trap_nest_depth
        /// stays truthful until the incoming context is loaded.
        u32 trap_stack_top;
        u32 trap_depth;
        u32 trap_stack_owned;
        u32 trap_stack_base;
        u32 trap_abandon;

        /// Registry membership while this heap context is live.  The static
        /// pool never links itself; context_create()/context_destroy() own
        /// the transitions for heap contexts.
        sparc::context_registry_link registry;
    };

    // The FPU image, 20 bytes of trap state and the 12-byte registry link
    // around the 64 KiB spill area, padded to the context's 8-byte alignment.
    //
    // These pins are the contract with context.S and trap.S: every field the
    // assembly addresses by offset is asserted here.  They exist because the
    // layout has drifted before - the registry link was added at the end of
    // the context, and the trap fields moved when trap_stack_top became a
    // diagnostic snapshot beside the authoritative trap_stack_base/depth.
    static_assert(sizeof(context) ==
                  ((600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 32 + 7) & ~7u));
    static_assert(__builtin_offsetof(context, sp) == 0);
    static_assert(__builtin_offsetof(context, o7) == 4);
    static_assert(__builtin_offsetof(context, psr) == 8);
    static_assert(__builtin_offsetof(context, l) == 12);
    static_assert(__builtin_offsetof(context, i) == 44);
    static_assert(__builtin_offsetof(context, tp) == 76);
    static_assert(__builtin_offsetof(context, wim) == 80);
    static_assert(__builtin_offsetof(context, ring_saved) == 84);
    static_assert(__builtin_offsetof(context, ring) == 88);
    static_assert(__builtin_offsetof(context, fpu) == 600);
    // The V8 load/store displacement is a signed 13-bit immediate.  Keep the
    // whole FPU image inside it: the assembler may truncate silently.
    static_assert(__builtin_offsetof(context, fpu) +
                      __builtin_offsetof(fpu_state, valid) <=
                  0xfff);
    static_assert(__builtin_offsetof(context, spill) == 740);
    static_assert(__builtin_offsetof(context, trap_stack_top) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot));
    static_assert(__builtin_offsetof(context, trap_depth) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 4);
    static_assert(__builtin_offsetof(context, trap_stack_owned) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 8);
    static_assert(__builtin_offsetof(context, trap_stack_base) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 12);
    static_assert(__builtin_offsetof(context, trap_abandon) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 16);
    static_assert(__builtin_offsetof(context, registry) ==
                  600 + sizeof(fpu_state) + 8 * sizeof(spill_slot) + 20);
    // context.S walks the saved ring window by window, one 64-byte stride.
    static_assert(__builtin_offsetof(context, ring[1]) -
                      __builtin_offsetof(context, ring[0]) ==
                  64);

    /// Trap stack geometry.  trap.S keeps the same numbers as assembly
    /// constants (TRAP_SLICE_SHIFT, TRAP_MAX_NEST, TRAP_FRAME_BYTES,
    /// TRAP_SNAPSHOT_BYTES, TRAP_CALLEE_BYTES): one 32 KiB slice per nesting
    /// level, three levels.  The deepest kernel path measured about 15.2 KiB,
    /// so a 16 KiB slice left too little margin.
    inline constexpr u32 trap_slice_bytes = 0x8000;
    inline constexpr u32 trap_max_nest    = 3;

    /// Bytes of the trap entry frame at the top of a nesting level's slice
    /// (trap.S TRAP_FRAME_BYTES).
    inline constexpr u32 trap_frame_bytes = 160;

    /// The ring snapshot a ring-3 software trap records next to its frame
    /// (trap.S): eight 16-word windows, WIM, eight spill depths, one pad
    /// word.  It is the full ring state at the point the C dispatch starts,
    /// which is exactly the state the return path expects to unwind, and it
    /// is what a forked child resumes from.
    inline constexpr u32 trap_snapshot_windows = 8;
    inline constexpr u32 trap_snapshot_words   = trap_snapshot_windows * 16 + 1 + 8 + 1;
    inline constexpr u32 trap_snapshot_bytes   = trap_snapshot_words * sizeof(u32);
    inline constexpr u32 trap_snapshot_wim     = trap_snapshot_windows * 16;
    inline constexpr u32 trap_snapshot_depth   = trap_snapshot_wim + 1;

    /// Space below the frame the C dispatch's frame bottom may use (64-byte
    /// register save area and the 6-word argument area).
    inline constexpr u32 trap_callee_bytes = 96;

    /// Bytes reserved per nesting level, and the offset of the frame from the
    /// level's slice top: sp = top - level * slice - trap_level_bytes, and
    /// the frame sits trap_callee_bytes above sp.
    inline constexpr u32 trap_level_bytes =
        trap_frame_bytes + trap_snapshot_bytes + trap_callee_bytes;

    /// Frame address of level `level` for a trap stack whose full top is
    /// `top`.
    inline constexpr u32 trap_frame_for(u32 top, u32 level) {
        return top - level * trap_slice_bytes - trap_level_bytes + trap_callee_bytes;
    }

    /// The ring-3 image a forked child resumes from.  It mirrors the
    /// syscall_return layout exactly (mode, %o0-%o5, pc, npc, psr, sp, o7,
    /// %l0-%l7, %i0-%i7, thread pointer), so a syscall_return can be copied
    /// into it opaquely.  Shared by generic_support.cpp (capture, caller
    /// image, signal context) and port.cpp (fork context preparation).
    struct user_image {
        u64 mode;
        u64 o[6];
        u64 pc;
        u64 npc;
        u64 psr;
        u64 sp;
        u64 o7;
        u64 l[8];
        u64 i[8];
        u64 tp;
    };

    /// Switch from `old_context` to `next_context`.
    extern "C" void context_switch(context* old_context, const context* next_context);

    /// Prepare a context that enters `entry(argument)` on `stack_top`.
    bool context_prepare_kernel_entry(context* value, u64 stack_top, u64 entry,
                                      u64 argument);
} // namespace astia::arch
