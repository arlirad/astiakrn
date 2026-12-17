#pragma once

#include <astia/common.hpp>

// Per-CPU interrupt plumbing for SMP bring-up on ARMv7-A.  The per-CPU state
// itself lives in port.cpp; the secondary entry in the boot layer drives
// these helpers.
namespace astia::arch::armv7::smp {
    /// Record `index`'s GIC target and configure its banked reschedule SGI.
    bool configure_local_interrupts(u32 index, u32 mpidr);

    /// Configure this core's banked timer PPI and arm the periodic tick.
    bool arm_local_timer();

    /// True once the boot CPU published every online CPU's scheduler state.
    bool scheduler_ready();

    /// Reschedule SGIs taken by the CPU with logical index `index`.
    u32 ipi_count(u32 index);

    /// Whether the CPU with logical index `index` has reported online.
    bool cpu_online(u32 index);

    /// Record whether the IRQ being dispatched interrupted user mode, so
    /// the timer tick can split CPU accounting.
    void note_irq_context(bool from_user);
    bool irq_from_user();
} // namespace astia::arch::armv7::smp
