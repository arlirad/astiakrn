#pragma once

#include <astia/common.hpp>

namespace astia::plat::sun4i::rtc {
    /// Read the A10 RTC and convert it to seconds since the Unix epoch.
    /// False when the registers hold an implausible date or the RTC is not
    /// modelled/powered.
    bool read_epoch(u64& seconds);
} // namespace astia::plat::sun4i::rtc
