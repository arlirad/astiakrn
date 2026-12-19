#include "readiness_waiter.hpp"

namespace astia::fs {
    namespace {
        core::spinlock g_waiter_lock;
    } // namespace

    readiness_waiter_registry& readiness_waiters() {
        static readiness_waiter_registry value;

        return value;
    }

    core::spinlock& readiness_waiter_lock() {
        return g_waiter_lock;
    }
} // namespace astia::fs
