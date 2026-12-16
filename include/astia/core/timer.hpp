#pragma once

#include <astia/arch/timer.hpp>
#include <astia/common.hpp>

namespace astia::core {
    /// Scheduler tick hook: wakes every coroutine whose delay expired.
    /// Runs in the timer interrupt, so it only queues resumptions.
    void run_timers(u64 now);

    namespace detail {
        /// Arms a one-shot callback for `nanoseconds` from now.  Returns
        /// false when there is no timer source or the queue is full.
        bool arm_timer_callback(void* owner, void (*callback)(void*), u64 nanoseconds);

        /// Removes `owner` from the queue; false when it already fired.
        bool disarm_timer(void* owner);

        /// Earliest armed deadline in monotonic nanoseconds, or 0 when the
        /// queue is empty.  The timer comparator is programmed from it.
        u64 earliest_timer_deadline();

        /// Removes `owner` from the queue and waits until a callback the timer
        /// core already dequeued for `owner` has returned.  On return no
        /// callback for `owner` is queued or running, so the caller may release
        /// the resources (or unmap the module code) the callback uses.
        /// Returns true when an entry was found.  Must not be called from the
        /// owner's own callback: that would wait on itself.
        bool quiesce_timer(void* owner);
    } // namespace detail

    /// Scheduler ticks (arch::timer_hz()) in nanoseconds, for the
    /// nanosecond timer API.
    inline u64 ticks_to_nanoseconds(u64 ticks) {
        const u32 hz = arch::timer_hz();
        if (hz == 0)
            return 0;

        return (ticks / hz) * nanoseconds_per_second +
               ((ticks % hz) * nanoseconds_per_second) / hz;
    }
} // namespace astia::core
