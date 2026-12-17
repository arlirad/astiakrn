#include <astia/arch/ppc64/timer.hpp>

namespace astia::arch::ppc64 {
    extern "C" u64 __ppc64_dec_state[];

    namespace {
        constexpr u32 state_count    = 3;
        constexpr u32 state_interval = 4;
        constexpr u32 state_budget   = 5;

        constexpr u32 spr_time_base_lower = 268;
        constexpr u32 spr_time_base_upper = 269;
        constexpr u16 msr_ee              = 0x8000;

        volatile u64* state() {
            return __ppc64_dec_state;
        }

        u64 published_timebase_frequency = 0;
    } // namespace

    void decrementer_start(u32 interval, u32 budget) {
        state()[state_count]    = 0;
        state()[state_interval] = interval;
        state()[state_budget]   = budget;

        const u64 value = interval;

        asm volatile("mtdec %0" : : "r"(value) : "memory");
    }

    u32 decrementer_count() {
        return static_cast<u32>(state()[state_count]);
    }

    void set_timebase_frequency(u64 frequency_hz) {
        published_timebase_frequency = frequency_hz;
    }

    u64 timebase_frequency() {
        return published_timebase_frequency;
    }

    u64 timebase_read() {
        u32 upper = 0;
        u32 lower = 0;
        u32 check = 0;

        do {
            asm volatile("mfspr %0, %1" : "=r"(upper) : "n"(spr_time_base_upper));
            asm volatile("mfspr %0, %1" : "=r"(lower) : "n"(spr_time_base_lower));
            asm volatile("mfspr %0, %1" : "=r"(check) : "n"(spr_time_base_upper));
        } while (upper != check);

        return (static_cast<u64>(upper) << 32) | lower;
    }

    void interrupts_enable() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        value |= msr_ee;

        asm volatile("mtmsrd %0, 1" : : "r"(value) : "memory");
        asm volatile("isync" : : : "memory");
    }

    void interrupts_disable() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        value &= ~static_cast<u64>(msr_ee);

        asm volatile("mtmsrd %0, 1" : : "r"(value) : "memory");
        asm volatile("isync" : : : "memory");
    }
} // namespace astia::arch::ppc64
