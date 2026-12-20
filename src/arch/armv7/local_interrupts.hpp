#pragma once

#include <astia/common.hpp>

// Per-CPU interrupt plumbing for SMP bring-up on ARMv7-A.  The per-CPU state
// itself lives in port.cpp; the secondary entry in the boot layer drives
// these helpers.
namespace astia::arch::armv7::smp {
    /// Bring-up outcome a secondary reports before it enters the scheduler.
    /// The boot CPU polls it through start(), so a failure becomes a boot
    /// error instead of an ignored return value or a timeout.
    enum class bringup_state : u32 {
        pending = 0,
        online,
        gic_interface_failed,
        local_interrupts_failed,
        timer_failed,
        vector_base_failed,
    };

    /// Record `index`'s GIC target and configure its banked reschedule SGI.
    bool configure_local_interrupts(u32 index, u32 mpidr);

    /// Configure this core's banked timer PPI and arm the periodic tick.
    bool arm_local_timer();

    /// Target-list bit recorded for the CPU with logical index `index`
    /// (0 when it has none).  IPI senders address CPUs by logical index.
    u32 gic_target(u32 index);

    /// Publish this CPU's bring-up outcome; `index` is its logical index.
    void report_bringup(u32 index, bringup_state state);

    /// Outcome the CPU with logical index `index` last reported.
    bringup_state bringup_of(u32 index);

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
