#include "timer.hpp"

#include <astia/arch/timer.hpp>

namespace astia::arch::mips64::timer {
    namespace {
        constexpr u32 status_interrupt_enable = 1u << 0;
        constexpr u32 status_timer_mask       = 1u << 15; // IM7

        u32 read_status() {
            u32 value = 0;

            __asm__ volatile("mfc0 %0, $12" : "=r"(value));

            return value;
        }

        void write_status(u32 value) {
            __asm__ volatile("mtc0 %0, $12" : : "r"(value) : "memory");
            __asm__ volatile("ehb");
        }
    } // namespace

    u32 count() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $9" : "=r"(value));

        return value;
    }

    u32 compare() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $11" : "=r"(value));

        return value;
    }

    void set_compare(u32 value) {
        __asm__ volatile("mtc0 %0, $11" : : "r"(value) : "memory");
        __asm__ volatile("ehb");
    }

    void rearm(u32 interval) {
        set_compare(count() + interval);
    }

    void enable_interrupt() {
        write_status(read_status() | status_timer_mask);
    }

    void enable() {
        write_status(read_status() | status_interrupt_enable);
    }

    void disable() {
        write_status(read_status() & ~status_interrupt_enable);
    }
} // namespace astia::arch::mips64::timer

// Generic timer contract.  The scheduler tick runs at `tick_hz`; the CP0
// Count period that produces it is calibrated when the interrupt entry lands
// (Count runs at half the CPU clock, which the platform must report).
namespace astia::arch {
    namespace {
        constexpr u32 tick_hz = 100;

        volatile u64 tick_count    = 0;
        volatile u64 next_event_ns = 0;
        timer_hook   tick_hook     = nullptr;
    } // namespace

    u64 timer_ticks() {
        return tick_count;
    }

    u32 timer_hz() {
        return tick_hz;
    }

    u64 timer_ns() {
        return tick_count * (1000000000ull / tick_hz);
    }

    u32 timer_resolution_ns() {
        return 1000000000u / tick_hz;
    }

    void arm_next_event(u64 deadline_ns) {
        if (deadline_ns == 0) {
            next_event_ns = 0;

            return;
        }

        next_event_ns = deadline_ns;
    }

    bool register_timer_hook(timer_hook hook) {
        tick_hook = hook;

        return true;
    }

    namespace mips64::timer {
        /// Called from the timer interrupt entry: advance the tick counter and
        /// run the scheduler hook.  Retained from the bring-up stage, where
        /// the interrupt handler rearms Compare itself.
        void account_tick(bool from_user) {
            tick_count = tick_count + 1;

            if (tick_hook != nullptr)
                tick_hook(from_user);
        }

        u64 next_event_deadline_ns() {
            return next_event_ns;
        }
    } // namespace mips64::timer
} // namespace astia::arch
