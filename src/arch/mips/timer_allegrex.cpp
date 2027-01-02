// Timer service for Allegrex (PSP). There is no usable CP0 Count/Compare, so
// the tick is system timer 0 behind the interrupt controller (IP2), and time
// comes from the SystemTime microsecond counter.
#include "board.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "psp_intc.hpp"
#include "timer.hpp"

namespace astia::arch::mips::timer {
    namespace {
        using namespace astia::plat::psp;

        u32 current_interval = 0;
        u64 tick_total       = 0;

        // SystemTime is 32 bits of microseconds and wraps after ~71 minutes.
        u32 last_low  = 0;
        u32 high_word = 0;

        u32 interval_us() {
            return current_interval / (nominal_count_hz / 1000000u);
        }

        void start_systimer0() {
            // jpcsp divides by the prescaler, so it must be set before the
            // timer runs. 1/48 makes the period count in microseconds.
            write32(systimer0_base + systimer_prescale_num, 1);
            write32(systimer0_base + systimer_prescale_den, 48);
            write32(systimer0_base + systimer_status,
                    systimer_running | systimer_irq_enable |
                        (interval_us() & systimer_period_mask));
        }
    } // namespace

    void arm_periodic(u32 interval) {
        current_interval = interval;

        start_systimer0();
        intc::set_enabled(irq_systimer0, true);

        cpu::write_status(cpu::read_status() | (1u << status_im2_bit) |
                          (1u << exception::status_ie_bit));
    }

    void rearm() {
        // Reading the status word acknowledges the interrupt.
        (void) read32(systimer0_base + systimer_status);
    }

    void disable() {
        intc::set_enabled(irq_systimer0, false);
        (void) read32(systimer0_base + systimer_status);
    }

    u32 interval() {
        return current_interval;
    }

    void note_tick() {
        tick_total = tick_total + 1;
    }

    u64 ticks() {
        return tick_total;
    }

    u64 now_ns() {
        const u32 state = cpu::irq_save();
        const u32 low   = read32(systime_base);

        if (low < last_low)
            ++high_word;

        last_low = low;

        const u64 us = (static_cast<u64>(high_word) << 32) | low;

        cpu::irq_restore(state);

        return us * 1000ull;
    }

    u32 resolution_ns() {
        return 1000;
    }

    void arm_next_event_ns(u64) {
        // One-shot deadlines aren't wired up; the periodic tick covers them
        // with up to one tick of slack.
    }
} // namespace astia::arch::mips::timer
