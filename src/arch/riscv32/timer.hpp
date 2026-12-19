#pragma once

#include <astia/arch/timer_source.hpp>
#include <astia/common.hpp>

// S-mode timer for the RISC-V 32-bit virt stage.  The time CSR is the
// counter (a time/timeh pair on RV32, read atomically); the compare value is
// programmed through OpenSBI's TIME extension, which owns the machine-mode
// timer on the boot hart.
namespace astia::arch::riscv32::timer {
    /// sie.STIE: supervisor timer interrupt enable.
    constexpr u32 supervisor_timer_interrupt = 1u << 5;

    /// Shared descriptor for the generic clock layer: counter = time CSR,
    /// arm = SBI TIME.
    extern astia::arch::timers::timer_source boot_timer;

    /// Counter value captured when the timebase frequency was published.
    extern u64 boot_start;

    /// 64-bit time CSR value, in ticks of the platform timebase.
    u64 read_time();

    /// Publish the platform timebase frequency (device tree, ACPI or
    /// calibration) to the shared timer-source descriptor.
    void set_frequency(u32 frequency_hz);

    /// Program the next timer interrupt `ticks` counter ticks from now.
    void set_interval(u64 ticks);

    /// One comparator register: the deadline to program is the earlier of
    /// the pending one (when it is still in the future) and the new one, so
    /// a later arm never postpones an earlier pending deadline.
    constexpr u64 next_comparator_deadline(u64 pending, u64 now, u64 deadline) {
        return pending > now && pending < deadline ? pending : deadline;
    }

    /// Unmask the supervisor timer interrupt and enable global interrupts.
    void enable_interrupt();

    /// Mask the supervisor timer interrupt and disable global interrupts.
    void disable_interrupt();
} // namespace astia::arch::riscv32::timer

namespace astia::arch {
    /// Deliver one periodic tick to the registered hook and re-arm the timer.
    void timer_dispatch();
} // namespace astia::arch
