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
        // Floating-point state: UltraSPARC has 32 double-precision registers
        // (%f0-%f62) plus the FSR and FPRS control/status words.  Nothing else
        // saves them, so a thread switch would leak one thread's FP values
        // into the next.  `valid` distinguishes a saved image from a context
        // that never executed FP (whose file is zeroed on load instead of
        // being handed another thread's registers).  The array is dense:
        // f[k] is %f(2k), so assembly and C walk it with the same 8-byte
        // stride.
        u64 f[32];
        u64 fsr;
        u32 fprs;
        u32 valid;
        // Register-window images spilled while this context runs.
        spill_state spill;
        /// Window selection for the resume path.  Kept after the spill area so
        /// the switched-register layout stays byte-identical to main; the
        /// fork path materialises their full offsets before adding the context.
        u64 cwp;
        u64 restore_window_state;
    };

    static_assert(sizeof(context) == 55 * sizeof(u64) + sizeof(spill_state));

    // ABI pins: context.S saves and loads these fields at fixed offsets
    // (CONTEXT_* in context.S).  Keep both sides in step.
    static_assert(__builtin_offsetof(context, sp) == 0x00);
    static_assert(__builtin_offsetof(context, pc) == 0x08);
    static_assert(__builtin_offsetof(context, l0) == 0x10);
    static_assert(__builtin_offsetof(context, l1) == 0x18);
    static_assert(__builtin_offsetof(context, l2) == 0x20);
    static_assert(__builtin_offsetof(context, l3) == 0x28);
    static_assert(__builtin_offsetof(context, l4) == 0x30);
    static_assert(__builtin_offsetof(context, l5) == 0x38);
    static_assert(__builtin_offsetof(context, l6) == 0x40);
    static_assert(__builtin_offsetof(context, l7) == 0x48);
    static_assert(__builtin_offsetof(context, i0) == 0x50);
    static_assert(__builtin_offsetof(context, i1) == 0x58);
    static_assert(__builtin_offsetof(context, i2) == 0x60);
    static_assert(__builtin_offsetof(context, i3) == 0x68);
    static_assert(__builtin_offsetof(context, i4) == 0x70);
    static_assert(__builtin_offsetof(context, i5) == 0x78);
    static_assert(__builtin_offsetof(context, i6) == 0x80);
    static_assert(__builtin_offsetof(context, i7) == 0x88);
    static_assert(__builtin_offsetof(context, tp) == 0x90);
    static_assert(__builtin_offsetof(context, f) == 0x98);
    static_assert(__builtin_offsetof(context, fsr) == 0x198);
    static_assert(__builtin_offsetof(context, fprs) == 0x1a0);
    static_assert(__builtin_offsetof(context, valid) == 0x1a4);
    static_assert(__builtin_offsetof(context, spill) == 0x1a8);
    static_assert(__builtin_offsetof(context, cwp) == 0x41e8);
    static_assert(__builtin_offsetof(context, restore_window_state) == 0x41f0);
    // The V9 load/store displacement is a signed 13-bit immediate and
    // clang's integrated assembler truncates an out-of-range one silently:
    // every byte the switch assembly touches must stay inside it.
    static_assert(__builtin_offsetof(context, f) + 0xff <= 0xfff);
    static_assert(__builtin_offsetof(context, valid) <= 0xfff);

    /// Switch from `old_context` to `next_context`.  Defined in context.S.
    extern "C" void context_switch(context* old_context, const context* next_context);
} // namespace astia::arch
