#include "sbi.hpp"

#include "csr.hpp"

namespace astia::arch::riscv32::sbi {
    namespace {
        constexpr u32 extension_time     = 0x54494d45;
        constexpr u32 extension_srst     = 0x53525354;
        constexpr u32 extension_shutdown = 0x08;

        constexpr u32 function_set_timer = 0;
        constexpr u32 function_reset     = 0;

        constexpr u32 reset_type_shutdown = 0;
        constexpr u32 reset_reason_none   = 0;
    } // namespace

    result call(u32 extension, u32 function, u32 arg0, u32 arg1, u32 arg2) {
        register u32 a0 __asm__("a0") = arg0;
        register u32 a1 __asm__("a1") = arg1;
        register u32 a2 __asm__("a2") = arg2;
        register u32 a6 __asm__("a6") = function;
        register u32 a7 __asm__("a7") = extension;

        __asm__ volatile("ecall"
                         : "+r"(a0), "+r"(a1)
                         : "r"(a2), "r"(a6), "r"(a7)
                         : "memory");

        return result{static_cast<long>(a0), static_cast<long>(a1)};
    }

    void set_timer(u64 deadline) {
        call(extension_time, function_set_timer, static_cast<u32>(deadline),
             static_cast<u32>(deadline >> 32));
    }

    [[noreturn]] void shutdown() {
        const result reset =
            call(extension_srst, function_reset, reset_type_shutdown, reset_reason_none);

        // Older firmware without SRST: legacy shutdown extension.
        if (reset.error != 0)
            call(extension_shutdown, 0);

        while (true) {
            csr::wait_for_interrupt();
        }
    }
} // namespace astia::arch::riscv32::sbi
