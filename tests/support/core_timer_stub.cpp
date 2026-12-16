#include <astia/core/timer.hpp>

// Minimal core timer hooks for host tests that link code referencing
// timeout_source but never arm a timeout.  Tests that exercise timeouts link
// support/timer_host.cpp instead.
namespace astia::core::detail {
    bool arm_timer_callback(void*, void (*)(void*), u64) {
        return false;
    }

    bool disarm_timer(void*) {
        return false;
    }
} // namespace astia::core::detail
