#include "timer_source.hpp"

namespace astia::plat::armv7_virt {
    namespace {
        // CNTP_CTL: ENABLE=1, IMASK=0 (unmasked).
        constexpr u32 physical_timer_control_enable = 1u << 0;

        // CNTP_TVAL is a 32-bit signed down-counter: the largest interval it
        // represents without wrapping into negative values.
        constexpr u64 generic_timer_max_interval = 0x7fffffffull;

        u32 read_frequency() {
            u32 value = 0;

            __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(value));

            return value;
        }

        u64 read_count() {
            u32 low  = 0;
            u32 high = 0;

            __asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(low), "=r"(high));

            return (static_cast<u64>(high) << 32) | low;
        }

        void arm_generic_timer(void*, u64 relative_ticks) {
            if (relative_ticks == 0)
                return;

            if (relative_ticks > generic_timer_max_interval)
                relative_ticks = generic_timer_max_interval;

            // CNTP_TVAL: reload the down-counter, then CNTP_CTL: enable and
            // unmask the physical timer interrupt.
            __asm__ volatile("mcr p15, 0, %0, c14, c2, 0"
                             :
                             : "r"(static_cast<u32>(relative_ticks))
                             : "memory");
            __asm__ volatile("mcr p15, 0, %0, c14, c2, 1"
                             :
                             : "r"(physical_timer_control_enable)
                             : "memory");
        }
    } // namespace

    astia::arch::timers::timer_source timer_source() {
        astia::arch::timers::timer_source descriptor{};

        descriptor.frequency_hz       = read_frequency();
        descriptor.counter_mask       = ~u64{0};
        descriptor.max_interval_ticks = generic_timer_max_interval;
        descriptor.context            = nullptr;
        descriptor.counter            = [](void*) { return read_count(); };
        descriptor.arm                = arm_generic_timer;
        descriptor.ack                = nullptr;

        return descriptor;
    }
} // namespace astia::plat::armv7_virt
