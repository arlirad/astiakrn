#pragma once

#include <astia/common.hpp>

// Supervisor Binary Interface calls into OpenSBI for the RISC-V virt stage:
// the S-mode timer is programmed through the TIME extension and the stage
// ends through the SRST extension.
namespace astia::arch::riscv64::sbi {
    struct result {
        long error = 0;
        long value = 0;
    };

    /// One SBI call: `extension`/`function` select the service, `arg0`
    /// through `arg2` are its arguments.
    result call(u64 extension, u64 function, u64 arg0 = 0, u64 arg1 = 0, u64 arg2 = 0);

    /// TIME extension: program stimecmp through OpenSBI with an absolute
    /// `deadline` in time CSR ticks.
    void set_timer(u64 deadline);

    /// Legacy console putchar (extension 0x01): one byte to the firmware
    /// console.  Used for diagnostics before the UART is mapped.
    void console_putchar(char value);

    /// SRST extension: power the machine off.  Does not return.
    [[noreturn]] void shutdown();
} // namespace astia::arch::riscv64::sbi
