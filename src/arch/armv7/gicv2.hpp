#pragma once

#include <astia/common.hpp>

// GICv2 (ARM Generic Interrupt Controller, version 2) for the ARMv7 stage.
// QEMU `virt` exposes one distributor and one CPU interface per CPU.
namespace astia::arch::armv7::gicv2 {
    /// GICv2 has at most eight CPU interfaces, one per logical CPU.
    constexpr u32 max_cpus = 8;

    constexpr u32 timer_irq           = 30;
    constexpr u32 spurious_irq        = 1023;
    constexpr u32 spurious_irq_group1 = 1022;

    /// Software-generated interrupt used as the scheduler's reschedule IPI.
    constexpr u32 reschedule_sgi = 0;

    /// True for the CPU-interface "no interrupt" IDs.  Group 0 and group 1
    /// report different spurious values.
    constexpr bool is_spurious(u32 irq) {
        return irq == spurious_irq || irq == spurious_irq_group1;
    }

    /// Configure and enable the distributor and this CPU's interface.  Both
    /// groups are enabled where the access is honoured (the secure view); a
    /// Non-secure guest only sees group 1 and the extra bit is ignored.
    bool initialize(u32 distributor_base, u32 cpu_interface_base);

    /// Distributor-wide setup: the boot CPU runs this exactly once before
    /// any secondary is released.
    bool initialize_distributor(u32 distributor_base);

    /// This CPU's banked CPU-interface setup.  Every core runs it for itself;
    /// the banked GICC registers are private even though the base address is
    /// the same.
    bool initialize_cpu_interface(u32 cpu_interface_base);

    void enable_interrupt(u32 irq);
    void disable_interrupt(u32 irq);

    /// Drop a pending interrupt (GICD_ICPENDR), so a level already asserted
    /// before its route was programmed is delivered once, not as a stale edge.
    void clear_pending(u32 irq);

    void set_priority(u32 irq, u8 priority);

    /// Program the interrupt's trigger type: edge-sensitive when `edge`,
    /// level-sensitive otherwise (GICD_ICFGR bit 1 of the interrupt's pair).
    void set_config(u32 irq, bool edge);

    /// Program the interrupt's CPU target byte.  PPI targets are banked per
    /// CPU but still reset to zero, so the owning CPU must claim its own
    /// interrupts before they are delivered.
    void set_target(u32 irq, u8 targets);

    /// Route an interrupt to group 1 (IRQ) or group 0 (FIQ).  Which group is
    /// visible depends on the security state of the GIC the guest runs on.
    void set_group(u32 irq, bool group_one);

    /// True when the distributor implements the Security extensions
    /// (GICD_TYPER.SecurityExtn).  The port then runs Non-secure and uses
    /// Group 1 for private interrupts; without them there is a single
    /// security state and the Group 0 path is the working one.
    bool security_extensions();

    /// Number of CPU interfaces the distributor implements
    /// (GICD_TYPER.CPUNumber + 1): the width of the target-list bitmask.
    /// 0 before initialize_distributor() latched the distributor.
    u32 cpu_interface_count();

    /// Send SGI `irq` to every CPU interface selected by `targets` (bit n is
    /// CPU interface n).  Uses the target-list form of GICD_SGIR, with NSATT
    /// set exactly when the GIC has Security extensions (a Non-secure sender
    /// then signals a Group 1 SGI).
    void send_sgi(u32 irq, u8 targets);

    /// The INTID field of a GICC_IAR image.
    constexpr u32 intid(u32 iar) {
        return iar & 0x3ff;
    }

    /// Acknowledge the highest pending interrupt.  Returns the raw GICC_IAR
    /// image (INTID plus CPUID); hand it back to end() unchanged.
    u32 acknowledge();

    /// Signal end of interrupt processing for an acknowledged IAR image.
    /// GICC_EOIR must receive the same value GICC_IAR returned, CPUID
    /// included, or a conforming GIC may not deactivate the interrupt.
    void end(u32 iar);
} // namespace astia::arch::armv7::gicv2
