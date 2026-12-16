#include "timer.hpp"

#include "csr.hpp"
#include "sbi.hpp"

namespace astia::arch::riscv64::timer {
    u64 read_time() {
        u64 value = 0;

        __asm__ volatile("rdtime %0" : "=r"(value));

        return value;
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
} // namespace astia::arch::riscv64::timer
