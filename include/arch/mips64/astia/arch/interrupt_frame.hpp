#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// Register state the MIPS64 vector entry saves for a faulting context.
    /// `sp` is the interrupted stack pointer; `epc` is the return address.
    struct interrupt_frame {
        u64 v0, v1;
        u64 a0, a1, a2, a3;
        u64 s0, s1, s2, s3, s4, s5, s6, s7;
        u64 fp, ra;
        u64 hi, lo;
        u64 epc, status, badvaddr, sp;
        u64 t9;
    };

    static_assert(sizeof(interrupt_frame) == 23 * sizeof(u64));
    static_assert(alignof(interrupt_frame) == 8);
} // namespace astia::arch
