#pragma once

#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

// Interrupt bookkeeping for the RISC-V 32-bit virt bring-up stage: the SBI
// timer tick counter and the PLIC external-interrupt path.
namespace astia::boot::riscv32::virt::irq {
    /// Timer interrupts delivered since the timer was armed.  Volatile: it is
    /// written by the trap handler and polled by the wait loop.
    extern volatile u32 timer_ticks;

    /// Publish the console and the PLIC coordinates resolved by the stage.
    void configure(astia::hw::uart16550* console, u32 plic_base, u32 plic_context);

    /// Reload value for each timer interrupt, in time CSR ticks.
    void set_timer_interval(u32 ticks);

    /// Count and re-arm the timer interrupt.
    void handle_timer();

    /// Claim, report and complete one PLIC interrupt.
    void handle_external();
} // namespace astia::boot::riscv32::virt::irq
