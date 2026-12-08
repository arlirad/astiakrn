#pragma once

#include <astia/common.hpp>

namespace astia::plat::aarch64_virt::psci {
    /// Select the conduit and version parsed from the device tree.  The
    /// default is HVC, matching the QEMU virt firmware contract.
    void configure(bool smc, u32 version, u64 cpu_on_function);

    bool configured_smc();
    u32  version();

    /// Issue one PSCI call on the configured conduit.  Returns the x0 result,
    /// or a negative PSCI error.
    i64 call(u64 function, u64 arg1 = 0, u64 arg2 = 0, u64 arg3 = 0);

    [[noreturn]] void system_off();
    [[noreturn]] void system_reset();

    /// PSCI CPU_ON.  `entry` is the physical entry point and `context` is
    /// passed in x0 to the secondary CPU.
    i64 cpu_on(u64 target_cpu, u64 entry, u64 context);
} // namespace astia::plat::aarch64_virt::psci
