#include "timer.hpp"

// Trap-table state shared with traps.S.
extern "C" astia::u64 timer_ticks;
extern "C" astia::u64 timer_interval;

namespace astia::arch::sparc64::timer {
    namespace {
        constexpr astia::u64 pstate_interrupt_enable = 0x2;

        // %tick<63> is NPT (non-privileged trap enable), not a counter bit;
        // %tick_cmpr<63> is INT_DIS, so the counter must be masked before it
        // is used to form a compare value.
        constexpr astia::u64 tick_counter_mask = 0x7fffffffffffffffull;
    } // namespace

    astia::u64 read_tick() {
        astia::u64 value = 0;

        __asm__ volatile("rd %%tick, %0" : "=r"(value));

        return value & tick_counter_mask;
    }

    void set_interval(astia::u64 ticks) {
        timer_interval = ticks;
    }

    astia::u64 interval() {
        return timer_interval;
    }

    void arm() {
        const astia::u64 next = read_tick() + timer_interval;

        __asm__ volatile("wr %0, %%tick_cmpr" : : "r"(next) : "memory");
    }

    astia::u64 read_compare() {
        astia::u64 value = 0;

        __asm__ volatile("rd %%tick_cmpr, %0" : "=r"(value));

        return value;
    }

    astia::u64 read_softint() {
        astia::u64 value = 0;

        __asm__ volatile("rd %%softint, %0" : "=r"(value));

        return value;
    }

    astia::u64 tick_count() {
        return timer_ticks;
    }

    void reset_tick_count() {
        timer_ticks = 0;
    }

    void set_pil(astia::u32 level) {
        const astia::u64 value = level;

        __asm__ volatile("wrpr %0, %%pil" : : "r"(value) : "memory");
    }

    void enable_interrupts() {
        astia::u64 pstate = 0;

        __asm__ volatile("rdpr %%pstate, %0" : "=r"(pstate));

        pstate |= pstate_interrupt_enable;

        __asm__ volatile("wrpr %0, %%pstate" : : "r"(pstate) : "memory");
    }

    void disable_interrupts() {
        astia::u64 pstate = 0;

        __asm__ volatile("rdpr %%pstate, %0" : "=r"(pstate));

        pstate &= ~pstate_interrupt_enable;

        __asm__ volatile("wrpr %0, %%pstate" : : "r"(pstate) : "memory");
    }

    void halt() {
        while (true) {
            __asm__ volatile("rd %%tick, %%g0" : : : "memory");
        }
    }
} // namespace astia::arch::sparc64::timer
