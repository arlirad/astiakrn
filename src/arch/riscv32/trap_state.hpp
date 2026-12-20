#pragma once

// Trap nesting state shared by the RISC-V 32-bit assembly vector and the
// per-hart C++ state.
//
// exception.S increments the hart's nesting counter before it writes the
// rest of the trap frame and decrements it on the way out.  A fault taken
// while a handler runs nests on the interrupted stack, so a counter above the
// cap means that nesting is unbounded: instead of silently exhausting the
// stack, the vector prints a diagnostic and halts.
//
// context.S re-bases the counter on a context switch.  A suspended trap's
// frames live on the suspended thread's stack, so they must not count
// against the stack the resumed thread runs on.

// The cap is bounded by the smallest stack a trap chain can run on: the
// 16 KiB boot trap stack in exception.S.  Each nesting level costs one
// 144-byte trap frame plus the C dispatch on top of it; the reserve below is
// a conservative per-level allowance for the IRQ dispatch that nests (the
// deepest single-level handlers are measured against the 64 KiB thread
// stacks instead, and stay the thread stack's responsibility).
#define RISCV32_TRAP_STACK_BYTES 16384
#define RISCV32_TRAP_FRAME_BYTES 144
#define RISCV32_TRAP_LEVEL_RESERVE 512
#define RISCV32_TRAP_NESTING_CAP 8

// riscv32_cpus[0].trap_nesting is the first field of the per-hart state that
// the assembly vector addresses by name.
#define RISCV32_TRAP_NESTING_OFFSET 0

#ifndef __ASSEMBLER__

#include <astia/common.hpp>

namespace astia::arch::riscv32 {
    inline constexpr u32 max_harts          = 8;
    constexpr u32        trap_nesting_cap   = RISCV32_TRAP_NESTING_CAP;
    constexpr u32        trap_stack_bytes   = RISCV32_TRAP_STACK_BYTES;
    constexpr u32        trap_frame_bytes   = RISCV32_TRAP_FRAME_BYTES;
    constexpr u32        trap_level_reserve = RISCV32_TRAP_LEVEL_RESERVE;

    // A full nesting chain must fit in the boot trap stack with room to
    // spare; if the cap or the budget changes, this fails at build time
    // instead of silently overrunning the stack at the moment the guard is
    // supposed to save the machine.
    static_assert(trap_nesting_cap * (trap_frame_bytes + trap_level_reserve) <=
                      trap_stack_bytes,
                  "trap nesting cap does not fit the boot trap stack budget");
}

#endif
