#include "timer.hpp"

namespace astia::arch::armv7::timer {
    namespace {
        constexpr u32 physical_timer_control_enable = 1u << 0;
    } // namespace

    u32 frequency() {
        u32 value = 0;

        __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(value));

        return value;
    }

    u64 physical_count() {
        u32 low  = 0;
        u32 high = 0;

        __asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(low), "=r"(high));

        return (static_cast<u64>(high) << 32) | low;
    }

    void set_physical_interval(u32 ticks) {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 0" : : "r"(ticks) : "memory");
    }

    void enable_physical_interrupt() {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 1"
                         :
                         : "r"(physical_timer_control_enable)
                         : "memory");
    }

    void disable_physical_interrupt() {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 1" : : "r"(0) : "memory");
    }
} // namespace astia::arch::armv7::timer
