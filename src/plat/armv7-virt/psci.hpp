#pragma once

#include <astia/common.hpp>

// PSCI power operations for the ARMv7 `virt` machine.  QEMU advertises the
// conduit in the device tree (HVC when EL2 is provided, SMC otherwise); the
// calls are made from supervisor mode and trap to the emulated firmware.
namespace astia::plat::armv7_virt::psci {
    /// Select the conduit and the CPU_ON function ID parsed from /psci.
    /// Until this runs the HVC conduit and the PSCI 0.2 32-bit CPU_ON call
    /// are assumed.
    void configure(bool use_smc, u32 cpu_on_function = 0x84000003);

    bool configured_smc();

    /// PSCI CPU_ON for the 32-bit calling convention.  `target_cpu` is the
    /// MPIDR affinity value, `entry` the physical address the CPU starts at,
    /// and `context` the value handed over in r0.  Returns 0 on success or a
    /// negative PSCI error code.
    i32 cpu_on(u32 target_cpu, u32 entry, u32 context);

    /// PSCI SYSTEM_OFF (32-bit function).  Does not return when the conduit
    /// is present; parks in WFI otherwise.
    [[noreturn]] void system_off();
} // namespace astia::plat::armv7_virt::psci
