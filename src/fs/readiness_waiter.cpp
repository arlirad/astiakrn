#include "readiness_waiter.hpp"

#include "state.hpp"

namespace astia::fs {
    readiness_waiter_registry& readiness_waiters() {
        return detail::state().readiness.waiters;
    }

    core::spinlock& readiness_waiter_lock() {
        return detail::state().readiness.lock;
    }
} // namespace astia::fs
