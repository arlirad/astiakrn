#include "rtc.hpp"

#include <cassert>

namespace {
    using astia::arch::x86_64::rtc_time;
    using astia::arch::x86_64::rtc_to_unix_seconds;

    astia::u64 unix_of(astia::u16 year, astia::u8 month, astia::u8 day, astia::u8 hour,
                       astia::u8 minute, astia::u8 second) {
        const rtc_time value{year, month, day, hour, minute, second};

        astia::u64 seconds = 0;

        assert(rtc_to_unix_seconds(value, seconds));

        return seconds;
    }

    void test_known_instants() {
        // Reference values from date(1): `date -u -d '...' +%s`.
        assert(unix_of(1970, 1, 1, 0, 0, 0) == 0);
        assert(unix_of(2026, 11, 30, 12, 34, 56) == 1796042096);
        assert(unix_of(2038, 1, 19, 3, 14, 7) == 2147483647);
    }

    void test_leap_years() {
        assert(unix_of(2024, 2, 29, 0, 0, 0) == 1709164800);
        assert(unix_of(2000, 2, 29, 0, 0, 0) == 951782400);

        // 1900 is not a leap year; 2000 (divisible by 400) is.
        rtc_time   value{1900, 2, 29, 0, 0, 0};
        astia::u64 seconds = 0;

        assert(!rtc_to_unix_seconds(value, seconds));

        value = rtc_time{2026, 2, 29, 0, 0, 0};

        assert(!rtc_to_unix_seconds(value, seconds));
    }

    void test_day_boundaries() {
        assert(unix_of(2026, 3, 1, 0, 0, 0) - unix_of(2026, 2, 28, 0, 0, 0) == 86400);
        assert(unix_of(2027, 1, 1, 0, 0, 0) - unix_of(2026, 12, 31, 0, 0, 0) == 86400);
        assert(unix_of(2026, 1, 1, 1, 0, 0) - unix_of(2026, 1, 1, 0, 0, 0) == 3600);
    }

    void test_rejects_impossible_values() {
        astia::u64 seconds = 0;

        const rtc_time cases[] = {
            {2026, 0, 1, 0, 0, 0},  {2026, 13, 1, 0, 0, 0},     {2026, 1, 0, 0, 0, 0},
            {2026, 1, 32, 0, 0, 0}, {2026, 1, 1, 24, 0, 0},     {2026, 1, 1, 0, 60, 0},
            {2026, 1, 1, 0, 0, 60}, {1969, 12, 31, 23, 59, 59},
        };

        for (const rtc_time& value : cases) {
            assert(!rtc_to_unix_seconds(value, seconds));
        }
    }

    void test_round_trip() {
        // Every stamp must survive seconds -> calendar -> seconds.
        const astia::u64 stamps[] = {
            0ull,          86400ull,      951782400ull,
            1700000000ull, 1797374848ull, 32503680000ull, // 3000-01-01
        };

        for (const astia::u64 stamp : stamps) {
            const rtc_time value = astia::arch::x86_64::unix_seconds_to_rtc(stamp);

            astia::u64 back = 0;

            assert(rtc_to_unix_seconds(value, back));
            assert(back == stamp);
        }
    }

    void test_calendar_values() {
        const rtc_time epoch = astia::arch::x86_64::unix_seconds_to_rtc(0);

        assert(epoch.year == 1970 && epoch.month == 1 && epoch.day == 1);
        assert(epoch.hour == 0 && epoch.minute == 0 && epoch.second == 0);

        const rtc_time leap =
            astia::arch::x86_64::unix_seconds_to_rtc(951782400ull); // 2000-02-29

        assert(leap.year == 2000 && leap.month == 2 && leap.day == 29);

        const rtc_time known = astia::arch::x86_64::unix_seconds_to_rtc(1797374848ull);

        assert(known.year == 2026);
    }
} // namespace

int main() {
    test_known_instants();
    test_leap_years();
    test_day_boundaries();
    test_rejects_impossible_values();
    test_round_trip();
    test_calendar_values();

    return 0;
}
