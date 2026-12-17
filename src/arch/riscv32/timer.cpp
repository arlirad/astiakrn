#include "timer.hpp"

#include "csr.hpp"
#include "sbi.hpp"

namespace astia::arch::riscv32::timer {
    u64 read_time() {
        u32 high  = 0;
        u32 low   = 0;
        u32 again = 0;

        // The low word may wrap between the two reads; repeat until the high
        // word is stable around the captured low word.
        do {
            __asm__ volatile("rdtimeh %0" : "=r"(high));
            __asm__ volatile("rdtime %0" : "=r"(low));
            __asm__ volatile("rdtimeh %0" : "=r"(again));
        } while (high != again);

        return (u64{high} << 32) | low;
    }

    void set_interval(u64 ticks) {
        sbi::set_timer(read_time() + ticks);
    }

    void enable_interrupt() {
        csr::set_sie(supervisor_timer_interrupt);
        csr::enable_interrupts();
    }

    void disable_interrupt() {
        csr::clear_sie(supervisor_timer_interrupt);
        csr::disable_interrupts();
    }
} // namespace astia::arch::riscv32::timer
