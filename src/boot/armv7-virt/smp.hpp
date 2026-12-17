#pragma once

#include <astia/boot/armv7/virt.hpp>
#include <astia/common.hpp>

// Secondary-CPU bring-up for the ARMv7 `virt` stage.  QEMU releases a
// secondary through PSCI CPU_ON at a physical entry trampoline; the
// trampoline installs the boot CPU's translation regime, the shared vectors,
// the core's own GICv2 CPU interface and timer PPI, and finally hands the CPU
// to the scheduler's idle thread.
namespace astia::boot::armv7::virt::smp {
    inline constexpr u32 max_secondaries = astia::boot::armv7::virt::max_cpus - 1;
    inline constexpr usz stack_bytes     = 0x8000;

    /// Start every non-boot CPU described by `info` through PSCI CPU_ON and
    /// wait (bounded) until each one reports online.  `online` receives the
    /// platform online count afterwards.  Returns false when a started CPU
    /// never came online or the tree asks for SMP without a usable PSCI node.
    bool start(const boot_info& info, u32& online);
} // namespace astia::boot::armv7::virt::smp
