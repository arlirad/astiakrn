#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/signal.hpp>

#include "fault.hpp"

// User page-fault plumbing, kept in its own translation unit so the host test
// can compile it against the riscv32 headers without the rest of port.cpp.
namespace astia::arch {
    namespace {
        user_fault_handler        fault_handler        = nullptr;
        user_fault_signal_handler fault_signal_handler = nullptr;
    } // namespace

    bool register_user_fault_handler(user_fault_handler handler) {
        fault_handler = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        fault_signal_handler = handler;

        return true;
    }

    /// The U-mode exceptions that are not memory faults map to their POSIX
    /// signals; page faults and everything else keep the generic mapping.
    /// SIGTRAP is termination-oriented: sepc stays at the ebreak, so a
    /// returning handler is re-entered (see fault.hpp).
    signal_number user_exception_signal(u64 error) {
        switch (static_cast<u32>(error)) {
        case 2: // illegal instruction
            return signal_number::ill;
        case 3: // breakpoint
            return signal_number::trap;
        default:
            return signal_number{};
        }
    }

    namespace riscv32 {
        bool handle_user_fault(u32 cause, u32 address, u32* frame) {
            // The resolver repairs memory faults only; other U-mode
            // exceptions (illegal instruction, breakpoint, misaligned
            // access) go straight to the signal path.
            if (is_user_fault_cause(cause) && fault_handler != nullptr &&
                fault_handler(address, cause == 15))
                return true;

            if (fault_signal_handler != nullptr) {
                auto* interrupt = reinterpret_cast<interrupt_frame*>(frame);

                if (fault_signal_handler(interrupt, address, cause))
                    return true;
            }

            return false;
        }
    } // namespace riscv32
} // namespace astia::arch
