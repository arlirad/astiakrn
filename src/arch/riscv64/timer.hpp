#pragma once

#include <astia/common.hpp>

// S-mode timer for the RISC-V virt stage.  The time CSR is the counter;
// the compare value is programmed through OpenSBI's TIME extension, which
// owns the machine-mode timer on the boot hart.
namespace astia::arch::riscv64::timer {
    /// sie.STIE: supervisor timer interrupt enable.
    constexpr u64 supervisor_timer_interrupt = 1u << 5;

    /// time CSR, in ticks of the platform timebase.
    u64 read_time();

    /// Program the next timer interrupt `ticks` counter ticks from now.
    void set_interval(u64 ticks);

    /// Unmask the supervisor timer interrupt and enable global interrupts.
    void enable_interrupt();

    /// Mask the supervisor timer interrupt and disable global interrupts.
    void disable_interrupt();
} // namespace astia::arch::riscv64::timer
