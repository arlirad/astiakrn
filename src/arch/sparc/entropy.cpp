#include <astia/arch/entropy.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "board.hpp"
#include "timer.hpp"

// sun4m has no hardware random source.  The Slavio system counter is exposed
// as the cycle counter, which the CSPRNG only mixes as weak material.  The
// SS-5's Mostek M48T08 timekeeper keeps a battery-backed time-of-day clock:
// it is the platform wall clock, and the seed policy counts a platform clock
// as strong because it varies per boot - it is not a cryptographic RNG.  The
// IDPROM bytes in the same part are constants per machine and are
// deliberately not offered as entropy.
namespace astia::arch {
    namespace {
        constexpr u32 nvram_tod = astia::plat::sparc_sun4m::nvram_base +
                                  astia::plat::sparc_sun4m::nvram_tod_offset;

        // M48T08 timekeeper register offsets from nvram_tod.
        constexpr u32 tod_control = 0;
        constexpr u32 tod_seconds = 1;
        constexpr u32 tod_minutes = 2;
        constexpr u32 tod_hours   = 3;
        constexpr u32 tod_weekday = 4;
        constexpr u32 tod_day     = 5;
        constexpr u32 tod_month   = 6;
        constexpr u32 tod_year    = 7;

        /// Control register: bit 7 freezes the clock registers for a read,
        /// bit 6 stops the oscillator (writes are only reliable while it is
        /// stopped), bits 5-0 are the calibration field.
        /// Serializes the frozen READ snapshot against the stopped-oscillator
        /// write sequence: a second reader restoring a control register with
        /// READ still set would leave the clock frozen.
        astia::core::spinlock clock_lock;

        constexpr u8 tod_read             = 0x80;
        constexpr u8 tod_stop             = 0x40;
        constexpr u8 tod_calibration_mask = 0x3f;

        volatile u8* tod_register(u32 index) {
            return reinterpret_cast<volatile u8*>(static_cast<usz>(nvram_tod + index));
        }

        /// Decode one BCD byte, or 0xff when a nibble is not decimal.
        u8 from_bcd(u8 value) {
            const u8 high = static_cast<u8>(value >> 4);
            const u8 low  = static_cast<u8>(value & 0x0f);

            if (high > 9 || low > 9)
                return 0xff;

            return static_cast<u8>(high * 10 + low);
        }

        bool leap_year(i32 year) {
            return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        }

        u8 days_in_month(i32 year, u32 month) {
            constexpr u8 lengths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

            if (month < 1 || month > 12)
                return 0;

            if (month == 2 && leap_year(year))
                return 29;

            return lengths[month - 1];
        }

        u8 to_bcd(u8 value) {
            return static_cast<u8>(((value / 10) << 4) | (value % 10));
        }

        /// Days from 1970-01-01 to y-m-d in the proleptic Gregorian calendar.
        /// Deliberately 32-bit: the freestanding image has no 64-bit division
        /// helpers, and the two-digit RTC year stays far inside i32.
        i32 days_from_civil(i32 year, u32 month, u32 day) {
            year -= month <= 2;

            const i32 era = (year >= 0 ? year : year - 399) / 400;
            const u32 yoe = static_cast<u32>(year - era * 400);
            const u32 doy = (153 * (month + (month > 2 ? -3u : 9u)) + 2) / 5 + day - 1;
            const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

            return era * 146097 + static_cast<i32>(doe) - 719468;
        }

        /// Civil date of a days-from-1970 count, the inverse of
        /// days_from_civil, used by the write path.
        void civil_from_days(i32 days, i32& year, u32& month, u32& day) {
            days += 719468;

            const i32 era = (days >= 0 ? days : days - 146096) / 146097;
            const u32 doe = static_cast<u32>(days - era * 146097);
            const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const u32 mp  = (5 * doy + 2) / 153;

            day   = doy - (153 * mp + 2) / 5 + 1;
            month = mp < 10 ? mp + 3 : mp - 9;
            year  = static_cast<i32>(yoe) + era * 400 + (month <= 2);
        }

        struct time_of_day {
            u8 second;
            u8 minute;
            u8 hour;
            u8 day;
            u8 month;
            u8 year; ///< Two BCD digits, offset from the 1968 base year.
        };

        /// Snapshot the clock registers.  The READ bit freezes them so the
        /// fields belong to one instant.
        time_of_day read_time_of_day() {
            volatile u8* control = tod_register(tod_control);

            const u8     saved   = *control;

            *control = static_cast<u8>(saved | tod_read);

            time_of_day value{};

            value.second = from_bcd(static_cast<u8>(*tod_register(tod_seconds) & 0x7f));
            value.minute = from_bcd(static_cast<u8>(*tod_register(tod_minutes) & 0x7f));
            value.hour   = from_bcd(static_cast<u8>(*tod_register(tod_hours) & 0x3f));
            value.day    = from_bcd(static_cast<u8>(*tod_register(tod_day) & 0x3f));
            value.month  = from_bcd(static_cast<u8>(*tod_register(tod_month) & 0x1f));
            value.year   = from_bcd(*tod_register(tod_year));

            *control = saved;

            return value;
        }
    } // namespace

    u32 hardware_random(u64* words, u32 capacity) {
        (void) words;
        (void) capacity;

        return 0;
    }

    u64 cycle_counter() {
        return astia::plat::sparc_sun4m::timer::read_counter(
            astia::plat::sparc_sun4m::system_timer_base);
    }

    bool wall_clock(u64& stamp) {
        astia::arch::interrupt_spinlock_guard guard(clock_lock);

        const time_of_day now = read_time_of_day();

        // The Sun timekeeper counts two BCD year digits from 1968, so the
        // century is unambiguous (1968-2067).
        const i32 year = astia::plat::sparc_sun4m::nvram_base_year + now.year;

        // 1968-1969 wrap below the epoch and the BCD decode reports invalid
        // nibbles as 0xff (year 2223), so both ends of the range are rejected.
        if (year < 1970 || year > 2067 || now.month < 1 || now.month > 12 ||
            now.day < 1 || now.day > days_in_month(year, now.month) || now.hour > 23 ||
            now.minute > 59 || now.second > 60)
            return false;

        const i32 days = days_from_civil(year, now.month, now.day);

        // Fits u32 until 2106; the two-digit year cannot express more.
        stamp = static_cast<u32>(days) * 86400u + now.hour * 3600u + now.minute * 60u +
                now.second;

        return true;
    }

    bool set_wall_clock(u64 stamp) {
        // The two BCD year digits can express 1968-2067 only, and the 32-bit
        // split keeps the freestanding image free of 64-bit division
        // helpers.  Anything outside is rejected rather than truncated.
        if (stamp > 0xffffffffull)
            return false;

        const u32 total = static_cast<u32>(stamp);
        const i32 days  = static_cast<i32>(total / 86400u);
        const u32 rest  = total % 86400u;

        i32 year  = 0;
        u32 month = 0;
        u32 day   = 0;

        civil_from_days(days, year, month, day);

        if (year < 1970 || year > 2067)
            return false;

        astia::arch::interrupt_spinlock_guard guard(clock_lock);

        volatile u8* control = tod_register(tod_control);

        const u8     saved   = *control;

        // The datasheet requires the oscillator stopped while writing.
        *control = static_cast<u8>((saved & tod_calibration_mask) | tod_stop);

        *tod_register(tod_seconds) = to_bcd(static_cast<u8>(rest % 60));
        *tod_register(tod_minutes) = to_bcd(static_cast<u8>((rest / 60) % 60));
        *tod_register(tod_hours)   = to_bcd(static_cast<u8>(rest / 3600));
        *tod_register(tod_weekday) = to_bcd(static_cast<u8>((days + 4) % 7));
        *tod_register(tod_day)     = to_bcd(static_cast<u8>(day));
        *tod_register(tod_month)   = to_bcd(static_cast<u8>(month));
        *tod_register(tod_year)    = to_bcd(
            static_cast<u8>((year - astia::plat::sparc_sun4m::nvram_base_year) % 100));

        *control = saved;

        return true;
    }
} // namespace astia::arch
