#pragma once

#include <astia/core/task.hpp>

namespace astia::proc {
    class thread;

    namespace detail {
        using wait_park_checkpoint = void (*)(thread& waiter);

        /// Test seam: runs after the waiter drains queued resumes and before it
        /// parks.  Null in production; the in-guest regression installs a
        /// checkpoint that yields, injecting the preemption that loses a wakeup.
        extern wait_park_checkpoint wait_park_checkpoint_hook;
    } // namespace detail

    /// Run a task on the current thread and park until it completes.
    /// The async syscall dispatcher and kernel boot/selftest drivers use
    /// this as the blocking boundary for coroutine code.  When
    /// `owns_cancellation` is set the handler owns cancellation: its wait is
    /// not a cancellation point, so a pending request neither aborts it on
    /// entry nor aborts the park, and it is delivered at the handler's next
    /// cancellation point instead.
    i64 run_task(core::task<i64> operation, bool owns_cancellation = false);
} // namespace astia::proc
