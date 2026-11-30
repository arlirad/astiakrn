#pragma once

#include <astia/common.hpp>

namespace astia::sys {
    /// Fallback when the platform exposes no wall clock (AArch64 today, or a
    /// machine whose RTC is absent/unreadable): the epoch images were built
    /// around.  A wrong-but-fixed time is still better than 1970.
    inline constexpr i64 realtime_epoch_fallback_sec = 1767225600;

    /// Anchor the realtime clock at `seconds` (Unix time) as of the current
    /// tick; realtime_now() counts from there.
    void set_realtime_epoch(i64 seconds);

    bool realtime_now(u64& sec, u64& nsec);
} // namespace astia::sys
