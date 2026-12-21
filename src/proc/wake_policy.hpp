#pragma once

#include "thread.hpp"

namespace astia::proc {
    /// Wake `value` and let `admit` give it a run slot or record a deferred
    /// wake.  Every wake source goes through here.
    ///
    /// Invariant: on success the thread is runnable and `admit` has either
    /// queued it or recorded its wake for a later retry; on failure the
    /// previous state is restored, so a caller that ignores the false return
    /// is not left with a runnable thread that has no run slot.
    template <typename Value, typename Admit>
    bool wake_thread(Value* value, Admit&& admit) {
        if (value == nullptr)
            return false;

        const thread_state previous = value->state();

        if (previous == thread_state::dead)
            return false;

        // Already dispatched: a running thread cannot be lost, and queueing
        // it again would run one thread twice.  A parked thread whose state
        // word still says running is the exception - a stale wake left it
        // running - and it is only admitted when a resume is queued for it.
        // Restoring `running` below on a failed admit is safe for the same
        // reason: the queued resume forces the next wake to admit.
        if (previous == thread_state::running && !value->has_pending_resume())
            return true;

        value->state(thread_state::runnable);

        if (admit(value))
            return true;

        value->state(previous);

        return false;
    }
} // namespace astia::proc
