#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// The frame src/arch/riscv64/exception.S builds for a trap.  It is the
    /// same image the fault/signal path needs, so the port exposes it under
    /// the generic name.  For a U-mode trap `sstatus` carries the user state
    /// and the saved stack pointer is in x[2].
    struct interrupt_frame {
        u64 x[32];
        u64 sepc;
        u64 sstatus;
        u64 scause;
        u64 stval;
        u64 f[32];
        u64 fcsr;
        u64 reserved;
    };

    static_assert(sizeof(interrupt_frame) == 0x230);
    static_assert(alignof(interrupt_frame) == 8);
} // namespace astia::arch
