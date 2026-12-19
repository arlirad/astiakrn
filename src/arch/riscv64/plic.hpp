#pragma once

#include <astia/common.hpp>

// PLIC (platform-level interrupt controller) access for the RISC-V virt
// stage.  Each hart has a machine-mode and a supervisor-mode context; the
// kernel runs in the supervisor context.
namespace astia::arch::riscv64::plic {
    /// First UART instance on the QEMU virt machine.
    constexpr u32 uart_irq = 10;

    /// sie.SEIE: supervisor external interrupt enable.
    constexpr u64 supervisor_external_interrupt = 1u << 9;

    /// Supervisor context of `hart`: contexts are numbered per hart, machine
    /// first, supervisor second.
    constexpr u32 context_for_hart(u32 hart) {
        return hart * 2 + 1;
    }

    /// Set the UART source priority, enable it for `context` and open the
    /// context threshold.
    void initialize(u64 base, u32 context);

    void set_priority(u64 base, u32 irq, u32 priority);
    void enable(u64 base, u32 context, u32 irq);
    void disable(u64 base, u32 context, u32 irq);
    void set_threshold(u64 base, u32 context, u32 threshold);

    /// Highest-priority pending interrupt for the context, 0 when none.
    u32 claim(u64 base, u32 context);

    /// Signal completion of a claimed interrupt.
    void complete(u64 base, u32 context, u32 irq);
} // namespace astia::arch::riscv64::plic
