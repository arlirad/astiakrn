#pragma once

#include <astia/common.hpp>

// PSCI power operations for the ARMv7 `virt` machine.  QEMU advertises the
// HVC conduit, so the calls are made from supervisor mode and trap to EL2.
namespace astia::plat::armv7_virt::psci {
    /// PSCI SYSTEM_OFF (32-bit function).  Does not return when the conduit
    /// is present; parks in WFI otherwise.
    [[noreturn]] void system_off();
} // namespace astia::plat::armv7_virt::psci
