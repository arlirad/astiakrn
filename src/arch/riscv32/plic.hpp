#pragma once

#include <astia/common.hpp>

// PLIC (platform-level interrupt controller) access for the RISC-V virt
// stage.  Each hart has a machine-mode and a supervisor-mode context; the
// kernel runs in the supervisor context.  All MMIO addresses are 32-bit on
// RV32.
namespace astia::arch::riscv32::plic {
    /// First UART instance on the QEMU virt machine.
    constexpr u32 uart_irq = 10;

    /// Harts the virt platform exposes a supervisor context for.  Routing is
    /// clamped to it so a bogus online mask cannot program context registers
    /// beyond the PLIC's window.
    constexpr u32 max_harts = 8;

    /// sie.SEIE: supervisor external interrupt enable.
    constexpr u32 supervisor_external_interrupt = 1u << 9;

    /// Supervisor context of `hart`: contexts are numbered per hart, machine
    /// first, supervisor second.
    constexpr u32 context_for_hart(u32 hart) {
        return hart * 2 + 1;
    }

    /// Set the UART source priority, enable it for `context` and open the
    /// context threshold.
    void initialize(u32 base, u32 context);

    /// Coordinates claimed source lines are routed through (the boot stage
    /// initialized them).  `hart_count` is how many harts get their S-mode
    /// context enabled - every hart that may take the interrupt.
    void set_route(u32 base, u32 hart_count);

    /// Update the hart count route_irq enables without touching the window
    /// (a hart just came online).
    void set_route_harts(u32 hart_count);

    /// Route a claimed line: priority plus enable for every routed hart's
    /// S-mode context.  Returns false when no route is set or `irq` is not a
    /// valid source (0), so a caller never assumes an undeliverable handler
    /// was installed.
    bool route_irq(u32 irq);

    void set_priority(u32 base, u32 irq, u32 priority);
    void enable(u32 base, u32 context, u32 irq);
    void set_threshold(u32 base, u32 context, u32 threshold);

    /// Highest-priority pending interrupt for the context, 0 when none.
    u32 claim(u32 base, u32 context);

    /// Signal completion of a claimed interrupt.
    void complete(u32 base, u32 context, u32 irq);
} // namespace astia::arch::riscv32::plic
