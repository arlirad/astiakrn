#pragma once

#include <astia/boot/aarch64/virt.hpp>
#include <astia/common.hpp>

// Secondary-CPU bring-up for the QEMU virt stage.  Each non-boot CPU is
// started through PSCI CPU_ON at a physical entry trampoline that installs the
// boot CPU's translation regime, the shared exception vectors, and the CPU's
// own GICv3 redistributor/CPU interface.  Secondaries park in WFE with IRQs
// masked; per-CPU scheduling and IPIs are deliberately out of scope here.
namespace astia::boot::aarch64::virt::smp {
    inline constexpr u32 max_secondaries = max_cpus - 1;
    inline constexpr usz stack_bytes     = 0x8000;

    struct cpu_result {
        u64  mpidr         = 0;
        u64  redistributor = 0;
        u32  affinity      = 0;
        bool online        = false;
    };

    /// Start every non-boot CPU described by `info` and wait for it to report
    /// online.  `results` receives one entry per FDT CPU, indexed like
    /// `info.cpus`.  `boot_redistributor` is recorded for the boot CPU so the
    /// caller can print a complete per-CPU table.  Returns false if a CPU is
    /// missing, PSCI rejects CPU_ON, or a secondary never reaches its online
    /// report.
    bool start(const boot_info& info, u64 boot_redistributor, cpu_result* results,
               u32 capacity, u32& online);

    /// True when the calling CPU is the boot CPU (affinity match).
    bool is_boot_cpu();

    /// Minimal secondary IRQ path: acknowledge, count an IPI SGI, complete.
    /// It never runs the boot CPU's generic router or scheduler handoff.
    void handle_secondary_irq();

    /// Send the IPI SGI to every secondary and return how many were sent.
    u32 broadcast_ipi();

    /// Number of IPIs observed by the CPU with `affinity`.
    u32 ipi_count(u32 affinity);
} // namespace astia::boot::aarch64::virt::smp
