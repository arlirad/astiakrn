#include "sbi.hpp"

#include "csr.hpp"

namespace astia::arch::riscv64::sbi {
    namespace {
        constexpr u64 extension_time     = 0x54494d45;
        constexpr u64 extension_srst     = 0x53525354;
        constexpr u64 extension_shutdown = 0x08;

        constexpr u64 function_set_timer = 0;
        constexpr u64 function_reset     = 0;

        constexpr u64 reset_type_shutdown = 0;
        constexpr u64 reset_reason_none   = 0;
    } // namespace

    result call(u64 extension, u64 function, u64 arg0, u64 arg1, u64 arg2) {
        register u64 a0 __asm__("a0") = arg0;
        register u64 a1 __asm__("a1") = arg1;
        register u64 a2 __asm__("a2") = arg2;
        register u64 a6 __asm__("a6") = function;
        register u64 a7 __asm__("a7") = extension;

        __asm__ volatile("ecall"
                         : "+r"(a0), "+r"(a1)
                         : "r"(a2), "r"(a6), "r"(a7)
                         : "memory");

        return result{static_cast<long>(a0), static_cast<long>(a1)};
    }

    void console_putchar(char value) {
        call(1, 0, static_cast<u64>(static_cast<u8>(value)));
    }

    void set_timer(u64 deadline) {
        call(extension_time, function_set_timer, deadline);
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
} // namespace astia::arch::riscv64::sbi
