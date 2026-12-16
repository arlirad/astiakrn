#pragma once

#include <astia/common.hpp>

// SPARC V8 common trap entry frame.
//
// The stage trap entry (src/arch/sparc/trap.S) pushes this image on the
// interrupted stack before calling the C dispatcher.  It holds the globals
// the dispatcher may clobber, the ring state registers the hardware wrote
// (%l1 = PC, %l2 = nPC in the trap window), the interrupted PSR (saved as
// %l0), the trap type register, %y and the interrupted stack pointer
// (%i6 of the trap window is the interrupted %o6).
//
// The generic interrupt router is a later milestone; this layout is the
// contract between the shared trap entry and any C handler.
namespace astia::arch {
    struct interrupt_frame {
        u32 g1;
        u32 g2;
        u32 g3;
        u32 g4;
        u32 g5;
        u32 g6;
        u32 g7;
        u32 psr; ///< Interrupted PSR (%l0 before the dispatcher call).
        u32 tbr; ///< Trap type register (%l3).
        u32 pc;  ///< Interrupted PC (%l1).
        u32 npc; ///< Interrupted nPC (%l2).
        u32 y;
        u32 sp; ///< Interrupted %o6 (stack pointer).
    };

    inline constexpr u64 interrupt_frame_gpr_offset = 0x00;
    inline constexpr u64 interrupt_frame_psr_offset = 0x1c;
    inline constexpr u64 interrupt_frame_tbr_offset = 0x20;
    inline constexpr u64 interrupt_frame_pc_offset  = 0x24;
    inline constexpr u64 interrupt_frame_npc_offset = 0x28;
    inline constexpr u64 interrupt_frame_y_offset   = 0x2c;
    inline constexpr u64 interrupt_frame_sp_offset  = 0x30;
    inline constexpr u64 interrupt_frame_size       = 0x34;

    static_assert(sizeof(interrupt_frame) == interrupt_frame_size);
    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
