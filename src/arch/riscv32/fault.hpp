#pragma once

#include <astia/common.hpp>
#include <astia/signal.hpp>

namespace astia::arch {
    /// Port hook: the signal a non-memory U-mode exception is reported as
    /// (SIGILL for an illegal instruction, SIGTRAP for a breakpoint), or an
    /// invalid signal to keep the generic SIGSEGV/SIGBUS mapping.
    signal_number user_exception_signal(u64 error);
} // namespace astia::arch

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

    /// What the trap door does with one exception.
    struct user_trap_plan {
        /// Hand it to the process/signal path.
        bool deliver = false;
        /// Report stval (faulting address) rather than sepc.
        bool address_is_stval = false;
        /// Run the kill-pending boundary after delivery.
        bool terminate_after = false;
    };

    /// Classify a trap: interrupts, the U-mode ecall door and S-mode traps
    /// are not user exceptions; everything else from U-mode is delivered.
    ///
    /// Breakpoints are termination-oriented on purpose: sepc is not advanced
    /// past the ebreak, so a SIGTRAP handler that returns re-executes it and
    /// is re-entered.  The encoding length is not knowable from the trap
    /// frame alone (c.ebreak is 16-bit and an execute-only page cannot be
    /// read back), so the port does not guess an offset.
    constexpr user_trap_plan plan_user_trap(u32 cause, u32 sstatus) {
        user_trap_plan plan{};

        if ((cause & (u32{1} << 31)) != 0) // interrupt
            return plan;

        if (cause == 8) // ecall from U-mode: the syscall door
            return plan;

        if ((sstatus & 0x100) != 0) // sstatus.SPP: came from S-mode
            return plan;

        plan.deliver          = true;
        plan.address_is_stval = fault_carries_address(cause);
        plan.terminate_after  = true;

        return plan;
    }

    /// Try to repair a U-mode page fault (lazy stack growth, copy-on-write)
    /// and, failing that, turn it into a signal.  `frame` is the trap frame;
    /// true means the trap may return to the interrupted instruction.
    bool handle_user_fault(u32 cause, u32 address, u32* frame);
} // namespace astia::arch::riscv32
