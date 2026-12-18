#pragma once

#include <astia/common.hpp>

// Entering unprivileged (USR) mode on ARMv7-A.
namespace astia::arch::armv7 {
    /// Enter USR mode at `entry` with the stack ending at `stack_top`.
    /// Does not return to the caller: control comes back only through an
    /// exception path, and the SVC stub's RFEIA returns to user mode unless
    /// the handler decides to stop.
    ///
    /// The USR CPSR inherits the caller's mask and flag bits (only the mode
    /// changes), so mask interrupts before the call when the user program
    /// must not take them.
    extern "C" [[noreturn]] void armv7_enter_user(u32 entry, u32 stack_top);
} // namespace astia::arch::armv7
