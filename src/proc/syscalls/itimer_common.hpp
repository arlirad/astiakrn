#pragma once

#include <astia/api/syscalls.h>
#include <astia/common.hpp>

#include "../proc.hpp"

#include <limits.h>

namespace astia::proc::syscalls::itimer_detail {
    inline bool valid_timeval(const astia_timeval& value) {
        return value.tv_sec >= 0 && value.tv_usec >= 0 &&
               value.tv_usec < static_cast<i64>(microseconds_per_second);
    }

    inline bool timeval_to_ticks(const astia_timeval& value, u32 hz, u64& ticks) {
        const u64 max     = ~u64{0};
        const u64 seconds = static_cast<u64>(value.tv_sec);

        if (seconds > (max - (microseconds_per_second - 1)) / microseconds_per_second)
            return false;

        const u64 microseconds =
            seconds * microseconds_per_second + static_cast<u64>(value.tv_usec);

        if (microseconds > (max - (microseconds_per_second - 1)) / hz)
            return false;

        ticks =
            (microseconds * hz + microseconds_per_second - 1) / microseconds_per_second;

        return true;
    }

    inline astia_timeval ticks_to_timeval(u64 ticks, u32 hz) {
        astia_timeval value{};

        if (hz == 0)
            return value;

        u64 seconds   = ticks / hz;
        u64 remainder = ticks % hz;
        u64 usec      = (remainder * microseconds_per_second + hz - 1) / hz;

        if (usec >= microseconds_per_second) {
            ++seconds;

            usec = 0;
        }

        value.tv_sec =
            seconds > static_cast<u64>(INT64_MAX) ? INT64_MAX : static_cast<i64>(seconds);
        value.tv_usec = static_cast<i64>(usec);

        return value;
    }

    inline astia_itimerval to_itimerval(const process::real_timer_state& state, u64 now,
                                        u32 hz) {
        astia_itimerval value{};

        if (state.deadline == 0)
            return value;

        value.it_interval = ticks_to_timeval(state.interval, hz);
        value.it_value =
            ticks_to_timeval(state.deadline > now ? state.deadline - now : 0, hz);

        return value;
    }
} // namespace astia::proc::syscalls::itimer_detail
