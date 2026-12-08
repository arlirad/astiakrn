#include "psci.hpp"

namespace astia::plat::aarch64_virt::psci {
    namespace {
        constexpr u64 function_cpu_on     = 0x84000003ULL;
        constexpr u64 function_cpu_on_64  = 0xC4000003ULL;
        constexpr u64 function_system_off = 0x84000008ULL;
        constexpr u64 function_system_rst = 0x84000009ULL;
        constexpr u32 version_1_0         = 0x00010000U;

        bool use_smc      = false;
        u32  psci_version = 0;

        u64 invoke(u64 function, u64 arg1, u64 arg2, u64 arg3) {
            register u64 x0 asm("x0") = function;
            register u64 x1 asm("x1") = arg1;
            register u64 x2 asm("x2") = arg2;
            register u64 x3 asm("x3") = arg3;

            if (use_smc) {
                asm volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
            }
            else {
                asm volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
            }

            return x0;
        }

        [[noreturn]] void halt() {
            while (true) {
                asm volatile("wfe");
            }
        }
    } // namespace

    void configure(bool smc, u32 version) {
        use_smc      = smc;
        psci_version = version;
    }

    bool configured_smc() {
        return use_smc;
    }

    u32 version() {
        return psci_version;
    }

    i64 call(u64 function, u64 arg1, u64 arg2, u64 arg3) {
        return static_cast<i64>(invoke(function, arg1, arg2, arg3));
    }

    [[noreturn]] void system_off() {
        (void) invoke(function_system_off, 0, 0, 0);

        halt();
    }

    [[noreturn]] void system_reset() {
        (void) invoke(function_system_rst, 0, 0, 0);

        halt();
    }

    i64 cpu_on(u64 target_cpu, u64 entry, u64 context) {
        const u64 function =
            psci_version >= version_1_0 ? function_cpu_on_64 : function_cpu_on;

        return static_cast<i64>(invoke(function, target_cpu, entry, context));
    }
} // namespace astia::plat::aarch64_virt::psci
