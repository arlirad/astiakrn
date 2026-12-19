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
        return limit_for_periods(
            periods_for_nanoseconds(static_cast<u64>(milliseconds) * 1000000u));
    }

    u64 periods_for_nanoseconds(u64 nanoseconds) {
        // Round up: the limit fires when the counter reaches it, so a
        // truncated value would fire early.  Divide first so adding the
        // rounding term cannot overflow at the top of the u64 range.
        return nanoseconds / timer_period_ns +
               (nanoseconds % timer_period_ns != 0 ? 1 : 0);
    }

    u32 limit_for_periods(u64 periods) {
        // The limit register is 31 bits with the low shift bits fixed at
        // zero, so longer intervals saturate instead of wrapping.
        if (periods > max_periods)
            periods = max_periods;

        return static_cast<u32>(periods << timer_period_shift);
    }
} // namespace astia::plat::sparc_sun4m::timer
