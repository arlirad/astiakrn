#include "smp.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "csr.hpp"
#include "sbi.hpp"
#include "timer.hpp"

namespace astia::arch::riscv64::smp {
    namespace {
        constexpr u32 stack_bytes = 16384;
        // Mirrors the platform board hart ceiling.
        constexpr u32 max_harts = 8;

        constexpr u64 extension_hsm       = 0x48534d;
        constexpr u64 function_hart_start = 0;

        alignas(16) u8 stacks[max_harts][stack_bytes]{};

        astia::atomic<u32> online{1};
        astia::atomic<u32> identity_mismatch{0};
        u32                configured = 1;

        void put_text(const char* text) {
            while (*text != '\0') {
                sbi::console_putchar(*text++);
            }
        }

        void put_decimal(u32 value) {
            char digits[10]{};
            u32  used = 0;

            if (value == 0) {
                sbi::console_putchar('0');

                return;
            }

            while (value != 0 && used < sizeof digits) {
                digits[used++] = static_cast<char>('0' + value % 10);
                value /= 10;
            }

            while (used != 0) {
                sbi::console_putchar(digits[--used]);
            }
        }
    } // namespace

    extern "C" u64 astia_secondary_satp = 0;

    extern "C" void astia_secondary_entry();

    void configure(u32 hart_count) {
        configured = hart_count == 0 ? 1 : hart_count;
        if (configured > max_harts)
            configured = max_harts;
    }

    bool start_harts() {
        if (configured <= 1)
            return true;

        astia_secondary_satp = csr::read_satp();

        for (u32 hart = 1; hart < configured; ++hart) {
            const u64 stack_top = reinterpret_cast<u64>(&stacks[hart][stack_bytes]);

            const sbi::result result =
                sbi::call(extension_hsm, function_hart_start, hart,
                          reinterpret_cast<u64>(&astia_secondary_entry), stack_top);

            if (result.error != 0)
                return false;
        }

        // Give the started harts time to reach C code (~100 ms at the
        // platform timebase).
        const u64 deadline = timer::read_time() + 1000000;

        while (online.load() < configured && timer::read_time() < deadline) {
        }

        const bool all_online  = online.load() >= configured;
        const bool identity_ok = identity_mismatch.load(memory_order::acquire) == 0;

        put_text("smp: ");
        put_decimal(online.load());
        put_text("/");
        put_decimal(configured);
        put_text(" harts online");

        if (!identity_ok)
            put_text(" (per-CPU identity mismatch)");

        put_text("\n");

        return all_online && identity_ok;
    }

    u32 online_harts() {
        return online.load();
    }

    extern "C" void astia_riscv64_secondary_main(u64 hart_id) {
        // The entry installed tp = hart id; verify the per-CPU identity C
        // code sees matches before publishing the hart online.  The boot
        // hart reports the result, so harts never interleave on the UART.
        if (astia::arch::cpu::current_index() != static_cast<u32>(hart_id))
            identity_mismatch.fetch_or(1u << (hart_id & 31), memory_order::acq_rel);

        online.fetch_add(1, memory_order::acq_rel);

        while (true) {
            csr::wait_for_interrupt();
        }
    }
} // namespace astia::arch::riscv64::smp
