#include "psci.hpp"

namespace astia::plat::armv7_virt::psci {
    namespace {
        constexpr u32 system_off_function = 0x84000008;
    } // namespace

    void system_off() {
        // HVC #0.  The instruction only assembles for ARMv7 with the
        // Virtualization Extensions, so it is encoded directly: the generic
        // ARMv7-A target stays the compile target and only the QEMU virt
        // machine (Cortex-A15) executes this path.
        __asm__ volatile("mov r0, %0\n\t.inst 0xe1400070"
                         :
                         : "r"(system_off_function)
                         : "r0", "memory");

        // Only reached when no EL2/hypervisor handles the call.
        while (true) {
            __asm__ volatile("wfi");
        }
    }
} // namespace astia::plat::armv7_virt::psci
