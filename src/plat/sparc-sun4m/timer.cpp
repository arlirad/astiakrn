#include "timer.hpp"

#include "board.hpp"

namespace astia::plat::sparc_sun4m::timer {
    namespace {
        volatile u32* register_at(u32 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(static_cast<usz>(base + offset));
        }
    } // namespace

    void set_limit(u32 base, u32 limit) {
        *register_at(base, limit_offset) = limit & limit_mask;
    }

    u32 read_limit(u32 base) {
        return *register_at(base, limit_offset);
    }

    u32 read_counter(u32 base) {
        return *register_at(base, counter_offset);
    }

    u32 read_status(u32 base) {
        return *register_at(base, status_offset);
    }

    u32 read_mode(u32 base) {
        return *register_at(base, mode_offset);
    }

    u32 limit_for_milliseconds(u32 milliseconds) {
        // One counter period is 500 ns, and the counter advances by
        // 2^timer_period_shift per period.  The product is 64-bit so the
        // conversion itself cannot wrap; the limit register is 31 bits with
        // the low shift bits fixed at zero, so longer intervals saturate.
        constexpr u32 max_periods = limit_mask >> timer_period_shift;
        const u32 periods = static_cast<u32>((static_cast<u64>(milliseconds) * 1000000u) /
                                             timer_period_ns);

        if (periods > max_periods)
            return max_periods << timer_period_shift;

        return periods << timer_period_shift;
    }
} // namespace astia::plat::sparc_sun4m::timer
