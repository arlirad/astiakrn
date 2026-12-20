#include "board.hpp"
#include "sun4i_rtc.hpp"

namespace astia::plat::sun4i::rtc {
    namespace {
        constexpr u32 ymd_offset = 0x04;
        constexpr u32 hms_offset = 0x08;

        constexpr u32 day_mask   = 0x1f;
        constexpr u32 month_mask = 0x0f;
        constexpr u32 year_mask  = 0x3f;
        constexpr u32 hour_mask  = 0x1f;
        constexpr u32 min_mask   = 0x3f;
        constexpr u32 sec_mask   = 0x3f;

        constexpr u32 year_base = 2010;

        volatile u32* reg(u32 offset) {
            return reinterpret_cast<volatile u32*>(rtc_base + offset);
        }

        /// Days since 1970-01-01 for a proleptic Gregorian date.
        i64 days_from_civil(i64 year, u32 month, u32 day) {
            year -= month <= 2 ? 1 : 0;

            const i64 era = (year >= 0 ? year : year - 399) / 400;
            const u32 yoe = static_cast<u32>(year - era * 400);
            const u32 doy =
                (153u * (month + (month > 2 ? -3u : 9u)) + 2u) / 5u + day - 1u;
            const u32 doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;

            return era * 146097 + static_cast<i64>(doe) - 719468;
        }
    } // namespace

    bool read_epoch(u64& seconds) {
        u32 ymd = 0;
        u32 hms = 0;

        // The RTC can tick between the two reads: retry until a pair is
        // stable, like the Linux driver.
        for (u32 attempt = 0; attempt < 4; ++attempt) {
            const u32 first_ymd = *reg(ymd_offset);
            const u32 first_hms = *reg(hms_offset);

            if (*reg(ymd_offset) == first_ymd && *reg(hms_offset) == first_hms) {
                ymd = first_ymd;
                hms = first_hms;

                break;
            }
        }

        if (ymd == 0 || hms == 0)
            return false;

        const u32 day   = ymd & day_mask;
        const u32 month = (ymd >> 8) & month_mask;
        const u32 year  = year_base + ((ymd >> 16) & year_mask);
        const u32 hour  = (hms >> 16) & hour_mask;
        const u32 min   = (hms >> 8) & min_mask;
        const u32 sec   = hms & sec_mask;

        if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || min > 59 ||
            sec > 59)
            return false;

        // Reject a few impossible day/month pairs without a full calendar.
        static constexpr u8 month_days[12] = {31, 29, 31, 30, 31, 30,
                                              31, 31, 30, 31, 30, 31};

        if (day > month_days[month - 1])
            return false;

        const i64 days = days_from_civil(static_cast<i64>(year), month, day);

        seconds = static_cast<u64>(days) * 86400u + hour * 3600u + min * 60u + sec;

        return true;
    }
} // namespace astia::plat::sun4i::rtc
