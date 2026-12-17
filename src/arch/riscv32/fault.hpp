#pragma once

#include <astia/common.hpp>

namespace astia::arch::riscv32 {
    /// The U-mode page-fault causes Sv32 can raise: instruction (12), load
    /// (13) and store (15) access faults.  Cause 14 is reserved.
    constexpr bool is_user_fault_cause(u32 cause) {
        return cause == 12 || cause == 13 || cause == 15;
    }

    /// Causes whose stval carries the faulting effective address: the three
    /// page faults plus the misaligned/access faults of load and store.
    /// Illegal instruction and breakpoint put instruction bits or zero
    /// there, so the signal reports sepc for those.
    constexpr bool fault_carries_address(u32 cause) {
        return cause == 4 || cause == 5 || cause == 6 || cause == 7 ||
               is_user_fault_cause(cause);
    }

    /// Try to repair a U-mode page fault (lazy stack growth, copy-on-write)
    /// and, failing that, turn it into a signal.  `frame` is the trap frame;
    /// true means the trap may return to the interrupted instruction.
    bool handle_user_fault(u32 cause, u32 address, u32* frame);
} // namespace astia::arch::riscv32
