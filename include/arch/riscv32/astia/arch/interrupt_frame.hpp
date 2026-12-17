#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// The frame src/arch/riscv32/exception.S builds for a trap.  It is the
    /// same image the fault/signal path needs, so the port exposes it under
    /// the generic name.  For a U-mode trap `sstatus` carries the user state
    /// and the saved stack pointer is in x[2].
    struct interrupt_frame {
        u32 x[32];
        u32 sepc;
        u32 sstatus;
        u32 scause;
        u32 stval;
    };

    static_assert(sizeof(interrupt_frame) == 0x90);
    static_assert(alignof(interrupt_frame) == 4);
} // namespace astia::arch
