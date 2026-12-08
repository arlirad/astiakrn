#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// The frame src/arch/aarch64/exception.S builds for a lower-EL exception.
    /// It is the same image the fault/signal path needs, so the port exposes
    /// it under the generic name.  `sp_el0` carries the interrupted user stack.
    struct interrupt_frame {
        u64 x[31];
        u64 elr_el1;
        u64 spsr_el1;
        u64 esr_el1;
        u64 far_el1;
        u64 sp_el0;
    };

    static_assert(sizeof(interrupt_frame) == 0x120);
    static_assert(alignof(interrupt_frame) == 8);
} // namespace astia::arch
