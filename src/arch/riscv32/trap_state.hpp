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

#define RISCV32_TRAP_NESTING_CAP 8

// riscv32_cpus[0].trap_nesting is the first field of the per-hart state that
// the assembly vector addresses by name.
#define RISCV32_TRAP_NESTING_OFFSET 0

#ifndef __ASSEMBLER__

#include <astia/common.hpp>

namespace astia::arch::riscv32 {
    constexpr u32 trap_nesting_cap = RISCV32_TRAP_NESTING_CAP;
}

#endif
