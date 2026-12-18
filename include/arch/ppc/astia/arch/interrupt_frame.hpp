#pragma once

#include <astia/common.hpp>

// ppc32 interrupt image.  Book E keeps the interrupted NIP/MSR in a
// save/restore pair that depends on the interrupt class (SRR, CSRR or
// MCSRR), and the interrupted stack in r1, which vectors.S saves as the
// first word of its frame.  This is the register set the exception vector
// actually saved, indexed exactly like the CPU: gpr[0..12] are r0..r12, so a
// signal frame can stage its arguments in gpr[3..5] and the matching
// registers are what the exception return restores.
namespace astia::arch {
    struct interrupt_frame {
        u32 interrupted_stack; ///< r1.
        u32 srr0;
        u32 srr1;
        u32 gpr[13]; ///< r0..r12.
        u32 lr;
        u32 cr;
        u32 xer;
        u32 ctr;
        u32 tp; ///< r13, the interrupted thread pointer.
    };

    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
