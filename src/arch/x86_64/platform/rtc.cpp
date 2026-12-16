#include "rtc.hpp"

#include <astia/arch/entropy.hpp>

#include "io.hpp"

namespace astia::arch::x86_64 {
    namespace {
        constexpr u8 register_seconds  = 0x00;
        constexpr u8 register_minutes  = 0x02;
        constexpr u8 register_hours    = 0x04;
        constexpr u8 register_day      = 0x07;
        constexpr u8 register_month    = 0x08;
        constexpr u8 register_year     = 0x09;
        constexpr u8 register_status_a = 0x0a;
        constexpr u8 register_status_b = 0x0b;
        constexpr u8 register_century  = 0x32;

        constexpr u8 status_a_update_in_progress = 0x80;
        constexpr u8 status_b_binary             = 0x04;
        constexpr u8 status_b_hour_24            = 0x02;
        constexpr u8 hour_pm                     = 0x80;

        u8 cmos_read(u8 index) {
            outb(0x70, index);

            return inb(0x71);
        }

        u8 decode(u8 raw, bool binary) {
            if (binary)
                return raw;

            return static_cast<u8>((raw & 0x0f) + 10 * ((raw >> 4) & 0x07));
        }

        bool write_rtc(const rtc_time& value) {
            // The RTC updates its registers one at a time; wait for the update
            // cycle to finish before writing any of them.
            for (u32 attempt = 0; attempt < 100000; ++attempt) {
                if ((cmos_read(register_status_a) & status_a_update_in_progress) == 0)
                    break;
            }

            if ((cmos_read(register_status_a) & status_a_update_in_progress) != 0)
                return false;

            const u8 status_b = cmos_read(register_status_b);

            const bool binary = (status_b & status_b_binary) != 0;
            const bool hour24 = (status_b & status_b_hour_24) != 0;

            const auto encode = [binary](u8 value) -> u8 {
                if (binary)
                    return value;

                return static_cast<u8>(((value / 10u) << 4) | (value % 10u));
            };

            u8 hours = value.hour;

            if (!hour24) {
                const bool pm  = hours >= 12;
                const u8   h12 = hours % 12u == 0 ? 12 : hours % 12u;

                hours = static_cast<u8>(h12 | (pm ? hour_pm : 0));
            }

            const struct {
                u8 index;
                u8 value;
            } registers[] = {
                {register_seconds, encode(value.second)},
                {register_minutes, encode(value.minute)},
                {register_hours, encode(hours)},
                {register_day, encode(value.day)},
                {register_month, encode(value.month)},
                {register_year, encode(static_cast<u8>(value.year % 100u))},
                {register_century, encode(static_cast<u8>(value.year / 100u))},
            };

            for (const auto& item : registers) {
                outb(0x70, item.index);
                outb(0x71, item.value);
            }

            return true;
        }

        bool read_rtc(rtc_time& out) {
            for (u32 attempt = 0; attempt < 100000 && (cmos_read(register_status_a) &
                                                       status_a_update_in_progress) != 0;
                 ++attempt) {
            }

            const u8 status_b = cmos_read(register_status_b);

            const bool binary = (status_b & status_b_binary) != 0;
            const bool hour24 = (status_b & status_b_hour_24) != 0;

            // The RTC updates its registers one at a time.  Read the block
            // twice and keep it only when the seconds field did not move
            // underneath the read; a torn block is a wrong date, not a
            // delayed one.
            for (u32 attempt = 0; attempt < 4; ++attempt) {
                const u8 seconds = cmos_read(register_seconds);
                const u8 minutes = cmos_read(register_minutes);
                const u8 hours   = cmos_read(register_hours);
                const u8 day     = cmos_read(register_day);
                const u8 month   = cmos_read(register_month);
                const u8 year    = cmos_read(register_year);

                if (cmos_read(register_seconds) != seconds)
                    continue;

                const bool pm   = !hour24 && (hours & hour_pm) != 0;
                u8         hour = decode(static_cast<u8>(hours & ~hour_pm), binary);

                if (!hour24) {
                    if (hour == 12)
                        hour = 0;

                    if (pm)
                        hour = static_cast<u8>(hour + 12);
                }

                u32 full_year = decode(year, binary);

                const u8 century = cmos_read(register_century);

                if (century >= 0x19 && century <= 0x21)
                    full_year += decode(century, binary) * 100;
                else
                    full_year += full_year < 70 ? 2000 : 1900;

                // A leap second reads as 60; Unix time has no representation
                // for it and a rejected reading would drop the whole clock.
                u8 second = decode(seconds, binary);
                if (second > 59)
                    second = 59;

                out.year   = static_cast<u16>(full_year);
                out.month  = decode(month, binary);
                out.day    = decode(day, binary);
                out.hour   = hour;
                out.minute = decode(minutes, binary);
                out.second = second;

                return true;
            }

            return false;
        }
    } // namespace
} // namespace astia::arch::x86_64

namespace astia::arch {
    /// Wall clock for the kernel: Unix seconds from the CMOS RTC.  The value
    /// is whatever the RTC stores; on PCs that is UTC (the documented
    /// convention) and QEMU's default `-rtc base=utc` matches it.
    bool wall_clock(u64& stamp) {
        x86_64::rtc_time value{};

        u64 seconds = 0;

        if (!x86_64::read_rtc(value) || !x86_64::rtc_to_unix_seconds(value, seconds))
            return false;

        stamp = seconds;

        return true;
    }

    /// Program the CMOS RTC from a Unix stamp; the kernel clock itself is
    /// updated by the clock_settime path.
    bool set_wall_clock(u64 stamp) {
        return x86_64::write_rtc(x86_64::unix_seconds_to_rtc(stamp));
    }
} // namespace astia::arch
