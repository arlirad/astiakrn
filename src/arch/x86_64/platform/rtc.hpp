#pragma once

#include <astia/common.hpp>

namespace astia::arch::x86_64 {
    /// One RTC reading, already converted from BCD and 12-hour form.
    struct rtc_time {
        u16 year   = 0; // full year, e.g. 2026
        u8  month  = 0; // 1..12
        u8  day    = 0; // 1..31
        u8  hour   = 0; // 0..23
        u8  minute = 0; // 0..59
        u8  second = 0; // 0..59
    };

    namespace detail {
        inline bool is_leap_year(u32 year) {
            return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        }

        inline u8 days_in_month(u32 year, u8 month) {
            static constexpr u8 lengths[12] = {31, 28, 31, 30, 31, 30,
                                               31, 31, 30, 31, 30, 31};

            if (month < 1 || month > 12)
                return 0;

            return month == 2 && is_leap_year(year) ? 29 : lengths[month - 1];
        }

        /// Days from 1970-01-01 to `year-month-day` (Howard Hinnant's
        /// days_from_civil, valid for the proleptic Gregorian calendar).
        inline i64 days_from_civil(i64 year, u32 month, u32 day) {
            year -= month <= 2 ? 1 : 0;

            const i64 era      = (year >= 0 ? year : year - 399) / 400;
            const u32 yoe      = static_cast<u32>(year - era * 400);
            const u32 adjusted = month > 2 ? month - 3 : month + 9;
            const u32 doy      = (153u * adjusted + 2u) / 5u + day - 1u;
            const u32 doe      = yoe * 365 + yoe / 4 - yoe / 100 + doy;

            return era * 146097 + static_cast<i64>(doe) - 719468;
        }
    } // namespace detail

    /// Seconds since 1970-01-01T00:00:00Z, or false for an impossible date.
    /// Pure calendar arithmetic: the CMOS transport lives in rtc.cpp, so this
    /// half is exercised by host tests without touching port I/O.
    inline bool rtc_to_unix_seconds(const rtc_time& value, u64& seconds) {
        if (value.year < 1970 || value.month < 1 || value.month > 12 || value.hour > 23 ||
            value.minute > 59 || value.second > 59)
            return false;

        if (value.day < 1 || value.day > detail::days_in_month(value.year, value.month))
            return false;

        const i64 days = detail::days_from_civil(value.year, value.month, value.day);

        seconds = static_cast<u64>(days) * hours_per_day * minutes_per_hour *
                      seconds_per_minute +
                  value.hour * minutes_per_hour * seconds_per_minute +
                  value.minute * seconds_per_minute + value.second;

        return true;
    }
} // namespace astia::arch::x86_64
