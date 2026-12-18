#include "psci.hpp"

namespace astia::plat::armv7_virt::psci {
    namespace {
        constexpr u32 function_cpu_on     = 0x84000003;
        constexpr u32 function_system_off = 0x84000008;

        bool use_smc     = false;
        u32  cpu_on_call = function_cpu_on;

        /// PSCI uses the ARM SMC calling convention: function in r0,
        /// arguments in r1-r3, result in r0.  HVC and SMC #0 are encoded
        /// directly because the generic ARMv7-A compile target does not
        /// guarantee the instructions assemble.
        [[nodiscard]] u32 invoke(u32 function, u32 arg1, u32 arg2, u32 arg3) {
            register u32 r0 asm("r0") = function;
            register u32 r1 asm("r1") = arg1;
            register u32 r2 asm("r2") = arg2;
            register u32 r3 asm("r3") = arg3;

            if (use_smc) {
                __asm__ volatile(".inst 0xe1600070"
                                 : "+r"(r0)
                                 : "r"(r1), "r"(r2), "r"(r3)
                                 : "r12", "cc", "memory");
            }
            else {
                __asm__ volatile(".inst 0xe1400070"
                                 : "+r"(r0)
                                 : "r"(r1), "r"(r2), "r"(r3)
                                 : "r12", "cc", "memory");
            }

            return r0;
        }
    } // namespace

    void configure(bool smc, u32 cpu_on_function) {
        use_smc     = smc;
        cpu_on_call = cpu_on_function == 0 ? function_cpu_on : cpu_on_function;
    }

    bool configured_smc() {
        return use_smc;
    }

    i32 cpu_on(u32 target_cpu, u32 entry, u32 context) {
        return static_cast<i32>(invoke(cpu_on_call, target_cpu, entry, context));
    }

    void system_off() {
        (void) invoke(function_system_off, 0, 0, 0);

        // Only reached when no EL2/hypervisor handles the call.
        while (true) {
            __asm__ volatile("wfi");
        }
    }
} // namespace astia::plat::armv7_virt::psci
