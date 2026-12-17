#pragma once

#include <astia/common.hpp>

// ppc32 interrupt image.  Book E keeps the interrupted NIP/MSR in a
// save/restore pair that depends on the interrupt class (SRR, CSRR or
// MCSRR), and the interrupted stack in r1, which vectors.S saves as the
// first word of its frame.  EL0-style fault delivery does not exist on ppc
// yet; the fields here are exactly what the M1 stubs can redirect.
namespace astia::arch {
    struct interrupt_frame {
        u32 interrupted_stack;
        u32 srr0;
        u32 srr1;
        /// r3..r10: the argument staging registers a signal trampoline reads.
        u32 gpr[8];
        u32 lr;
        u32 cr;
        /// r13, the interrupted thread pointer.
        u32 tp;
    };

    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
