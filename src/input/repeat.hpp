#pragma once

#include <astia/common.hpp>
#include <astia/input/key.hpp>

namespace astia::input {
    /// Typematic repeat state machine, free of timers so host tests can drive
    /// it with a synthetic clock. The device layer owns the actual timer and
    /// calls tick() from the timer callback.
    struct typematic {
        /// Delay before the first repeat and the period between repeats.
        static constexpr u64 delay_ns  = 500'000'000;
        static constexpr u64 period_ns = 33'333'333;

        key  code        = key::none;
        u64  deadline_ns = 0;
        bool armed       = false;

        /// Starts repeat for a newly pressed key. The most recent key wins:
        /// pressing another key moves repeat to it.
        void press(key pressed, u64 now_ns) {
            code        = pressed;
            deadline_ns = now_ns + delay_ns;
            armed       = true;
        }

        /// Stops repeat when its key is released. Releasing any other key
        /// leaves repeat running.
        void release(key released) {
            if (released != code)
                return;

            reset();
        }

        /// Returns the key to repeat once a deadline elapsed and schedules
        /// the next one. Returns key::none when nothing is due.
        key tick(u64 now_ns) {
            if (!armed || now_ns < deadline_ns)
                return key::none;

            deadline_ns = now_ns + period_ns;

            return code;
        }

        void reset() {
            code        = key::none;
            deadline_ns = 0;
            armed       = false;
        }
    };
} // namespace astia::input
