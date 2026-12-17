#pragma once

#include <astia/common.hpp>

// SPARC V8 common trap entry frame.
//
// The trap entry (src/arch/sparc/trap.S) builds this image in the per-level
// trap area: the globals and the trap state, the interrupted window's
// %o0-%o7 (they are the trap window's %i0-%i7), and a snapshot of the
// callee-saved window's %l0-%l7 / %i0-%i7.  The frame is 160 bytes (32 words
// plus padding); the generic fields come first, so generic code can keep
// treating it as an interrupt_frame.
//
// Offsets are the contract with trap.S: keep the two sides in sync.
namespace astia::arch {
    struct interrupt_frame {
        u32 g1;
        u32 g2;
        u32 g3;
        u32 g4;
        u32 g5;
        u32 g6;
        u32 g7;
        u32 psr; ///< Trap-time PSR (CWP = trap window, S=1, ET=0).
        u32 tbr; ///< Trap type register.
        u32 pc;  ///< Interrupted PC (%l1).
        u32 npc; ///< Interrupted nPC (%l2).
        u32 y;
        u32 sp;        ///< Interrupted %o6.
        u32 wim;       ///< Saved WIM (not restored on return).
        u32 o[6];      ///< Interrupted %o0-%o5.
        u32 user_l[8]; ///< Callee-saved window %l0-%l7.
        u32 user_i[8]; ///< Callee-saved window %i0-%i7.
        u32 user_o7;   ///< Interrupted %o7.
        u32 pad[3];    ///< 160-byte stride.
    };

    inline constexpr u64 interrupt_frame_gpr_offset = 0x00;
    inline constexpr u64 interrupt_frame_psr_offset = 0x1c;
    inline constexpr u64 interrupt_frame_tbr_offset = 0x20;
    inline constexpr u64 interrupt_frame_pc_offset  = 0x24;
    inline constexpr u64 interrupt_frame_npc_offset = 0x28;
    inline constexpr u64 interrupt_frame_y_offset   = 0x2c;
    inline constexpr u64 interrupt_frame_sp_offset  = 0x30;
    inline constexpr u64 interrupt_frame_size       = 160;

    static_assert(sizeof(interrupt_frame) == interrupt_frame_size);
    static_assert(alignof(interrupt_frame) == 4);
    static_assert(__builtin_offsetof(interrupt_frame, user_l) == 0x50);
    static_assert(__builtin_offsetof(interrupt_frame, user_i) == 0x70);
    static_assert(__builtin_offsetof(interrupt_frame, user_o7) == 0x90);
} // namespace astia::arch
