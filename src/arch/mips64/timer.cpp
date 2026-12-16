#include "timer.hpp"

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
