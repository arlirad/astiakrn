#pragma once

#include <astia/error.hpp>
#include <astia/optional.hpp>

namespace astia::ext4 {
    /// Unwrap the result of a coroutine that reports a boolean: an engaged
    /// false and a disengaged failure are both "did not succeed".
    inline bool task_ok(optional<bool> result) {
        return result && result.value;
    }

    /// Unwrap a coroutine that returns an errno-style code.  A disengaged
    /// result is a task failure, not success.
    inline long task_code(optional<long> result) {
        return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    template <typename T>
    inline T task_value(optional<T> result) {
        return result ? static_cast<T&&>(result.value) : T{};
    }
} // namespace astia::ext4
