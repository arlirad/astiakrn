#pragma once

#include <astia/common.hpp>

// Supervisor Binary Interface calls into OpenSBI for the RISC-V virt stage:
// the S-mode timer is programmed through the TIME extension and the stage
// ends through the SRST extension.  RV32 passes SBI arguments as 32-bit
// registers, so a 64-bit TIME deadline travels as a low/high register pair.
namespace astia::arch::riscv32::sbi {
    struct result {
        long error = 0;
        long value = 0;
    };

    /// One SBI call: `extension`/`function` select the service, `arg0`
    /// through `arg2` are its arguments in a0 through a2.
    result call(u32 extension, u32 function, u32 arg0 = 0, u32 arg1 = 0, u32 arg2 = 0);

    /// TIME extension: program the timer through OpenSBI with an absolute
    /// `deadline` in time CSR ticks (a0 low word, a1 high word).
    void set_timer(u64 deadline);

    /// SRST extension: power the machine off.  Does not return.
    [[noreturn]] void shutdown();
} // namespace astia::arch::riscv32::sbi
