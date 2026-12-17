#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv64 {
    /// Try to repair a U-mode page fault (lazy stack growth, copy-on-write)
    /// and, failing that, turn it into a signal.  `frame` is the trap frame;
    /// true means the trap may return to the interrupted instruction.
    bool handle_user_fault(u64 cause, u64 address, u64* frame);
} // namespace astia::arch::riscv64
