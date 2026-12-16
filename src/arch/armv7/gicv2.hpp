#pragma once

#include <astia/common.hpp>

// GICv2 (ARM Generic Interrupt Controller, version 2) for the ARMv7 stage.
// QEMU `virt` exposes one distributor and one CPU interface per CPU.
namespace astia::arch::armv7::gicv2 {
    constexpr u32 timer_irq           = 30;
    constexpr u32 spurious_irq        = 1023;
    constexpr u32 spurious_irq_group1 = 1022;

    /// True for the CPU-interface "no interrupt" IDs.  Group 0 and group 1
    /// report different spurious values.
    constexpr bool is_spurious(u32 irq) {
        return irq == spurious_irq || irq == spurious_irq_group1;
    }

    /// Configure and enable the distributor and this CPU's interface.  Both
    /// groups are enabled where the access is honoured (the secure view); a
    /// Non-secure guest only sees group 1 and the extra bit is ignored.
    bool initialize(u32 distributor_base, u32 cpu_interface_base);

    void enable_interrupt(u32 irq);
    void disable_interrupt(u32 irq);
    void set_priority(u32 irq, u8 priority);

    /// Program the interrupt's CPU target byte.  PPI targets are banked per
    /// CPU but still reset to zero, so the owning CPU must claim its own
    /// interrupts before they are delivered.
    void set_target(u32 irq, u8 targets);

    /// Route an interrupt to group 1 (IRQ) or group 0 (FIQ).  Which group is
    /// visible depends on the security state of the GIC the guest runs on.
    void set_group(u32 irq, bool group_one);

    /// Acknowledge the highest pending interrupt, or `spurious_irq`.
    u32 acknowledge();

    /// Signal end of interrupt processing for an acknowledged ID.
    void end(u32 irq);
} // namespace astia::arch::armv7::gicv2
