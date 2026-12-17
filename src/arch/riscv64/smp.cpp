#include "smp.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "../../proc/scheduler.hpp"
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

        constexpr u32 no_index = 0xffffffffu;

        astia::atomic<u32> online{1};
        astia::atomic<u32> identity_mismatch{0};
        astia::atomic<u32> scheduler_online{0};

        // Logical CPU index -> physical hart id (index 0 is the boot hart)
        // and the count of assigned indices.
        u32 hart_ids[max_harts]{};
        u32 hart_total = 1;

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

    // Physical hart id -> logical CPU index, read by smp_entry.S before the
    // hart can run C code.
    extern "C" u32 astia_hart_index_map[max_harts]{};

    extern "C" void astia_secondary_entry();

    void configure(const u32* ids, u32 count, u32 boot_hart_id) {
        for (u32 hart = 0; hart < max_harts; ++hart) {
            astia_hart_index_map[hart] = no_index;
        }

        hart_total  = 1;
        hart_ids[0] = boot_hart_id;

        if (boot_hart_id < max_harts)
            astia_hart_index_map[boot_hart_id] = 0;

        for (u32 entry = 0; entry < count && hart_total < max_harts; ++entry) {
            const u32 id = ids[entry];

            if (id >= max_harts || astia_hart_index_map[id] != no_index)
                continue;

            astia_hart_index_map[id] = hart_total;
            hart_ids[hart_total]     = id;

            ++hart_total;
        }
    }

    bool start_harts() {
        if (hart_total <= 1)
            return true;

        astia_secondary_satp = csr::read_satp();

        // Publish the hart->index map and the boot hart's satp before any
        // secondary can read them.
        asm volatile("fence rw, rw" ::: "memory");

        for (u32 index = 1; index < hart_total; ++index) {
            const u64 stack_top = reinterpret_cast<u64>(&stacks[index][stack_bytes]);

            const sbi::result result =
                sbi::call(extension_hsm, function_hart_start, hart_ids[index],
                          reinterpret_cast<u64>(&astia_secondary_entry), stack_top);

            if (result.error != 0)
                return false;
        }

        // Give the started harts time to reach C code (~100 ms at the
        // platform timebase).
        const u64 deadline = timer::read_time() + 1000000;

        while (online.load() < hart_total && timer::read_time() < deadline) {
        }

        const bool all_online  = online.load() >= hart_total;
        const bool identity_ok = identity_mismatch.load(memory_order::acquire) == 0;

        put_text("smp: ");
        put_decimal(online.load());
        put_text("/");
        put_decimal(hart_total);
        put_text(" harts online");

        if (!identity_ok)
            put_text(" (per-CPU identity mismatch)");

        put_text("\n");

        return all_online && identity_ok;
    }

    u32 online_harts() {
        return online.load();
    }

    u32 hart_count() {
        return hart_total;
    }

    void note_scheduler_ready() {
        scheduler_online.store(1, memory_order::release);
    }

    bool scheduler_ready() {
        return scheduler_online.load(memory_order::acquire) != 0;
    }

    extern "C" void astia_riscv64_secondary_main(u64 hart_id) {
        // The entry mapped this hart's SBI id through astia_hart_index_map;
        // verify the logical index leads back to the same physical hart.
        // The boot hart reports the result, so harts never interleave on
        // the UART.
        const u32 index = astia::arch::cpu::current_index();

        if (index >= max_harts || hart_ids[index] != static_cast<u32>(hart_id))
            identity_mismatch.fetch_or(1u << (index & 31), memory_order::acq_rel);

        online.fetch_add(1, memory_order::acq_rel);

        // The boot CPU publishes this hart's scheduler state during its
        // scheduler init step; then this hart owns its idle thread.
        while (!scheduler_ready()) {
            astia::arch::cpu::relax();
        }

        if (astia::proc::scheduler::start_cpu(index)) {
            // The idle thread is current now; this hart's timer is its
            // wake source (each SBI call programs the calling hart).
            if (timer::boot_timer.frequency_hz != 0)
                timer::set_interval(timer::boot_timer.frequency_hz / 100);

            timer::enable_interrupt();

            while (true) {
                csr::wait_for_interrupt();

                if (astia::arch::cpu::consume_reschedule() ||
                    astia::arch::cpu::consume_should_yield())
                    astia::proc::scheduler::yield();
            }
        }

        while (true) {
            csr::wait_for_interrupt();
        }
    }
} // namespace astia::arch::riscv64::smp
