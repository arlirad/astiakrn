#pragma once

#include <astia/common.hpp>

// Slavio system counter/timer (timer 0) on the sun4m SS-5.
//
// The 31-bit counter advances by 512 every 500 ns.  Timer 0 lives at
// 0x71d10000 and raises its interrupt when the counter reaches the limit
// register; reading the limit register clears the interrupt.  Registers per
// QEMU hw/timer/slavio_timer.c.
namespace astia::plat::sparc_sun4m::timer {
    inline constexpr u32 limit_offset   = 0x00;
    inline constexpr u32 counter_offset = 0x04;
    inline constexpr u32 status_offset  = 0x0c;
    inline constexpr u32 mode_offset    = 0x10;

    /// Mask kept by the limit register (bit 31 is the "reached" flag).
    inline constexpr u32 limit_mask = 0x7fffffff;

    /// Counter period: the 31-bit counter advances by 512 every 500 ns.
    inline constexpr u32 timer_period_shift = 9;
    inline constexpr u32 timer_period_ns    = 500;

    /// Largest period count the limit can hold: 22 bits (31 bits of limit
    /// with the counter's nine fixed low bits).
    inline constexpr u32 max_periods = limit_mask >> timer_period_shift;

    /// Periodic system-timer interval programmed by the boot step (and the
    /// stage proof) and assumed by the arch timer accounting.  One place so
    /// the programming and tick-to-nanoseconds conversion cannot disagree.
    inline constexpr u32 interrupt_interval_ms = 10;

    /// Program the limit from a page-aligned base.  The register is 31 bits
    /// with the low nine bits fixed at zero.
    void set_limit(u32 base, u32 limit);

    /// Read the limit register; this also clears the interrupt condition.
    u32 read_limit(u32 base);

    /// Read the running counter (31 bits plus the reached flag).
    u32 read_counter(u32 base);

    /// Read the run status bit.
    u32 read_status(u32 base);

    /// Read the user/system mode bits (one per CPU).
    u32 read_mode(u32 base);

    /// Convert a millisecond interval into a limit value.
    u32 limit_for_milliseconds(u32 milliseconds);

    /// Convert a counter period count into a limit value, saturating at the
    /// largest representable interval.
    u32 limit_for_periods(u64 periods);

    /// Counter periods covering `nanoseconds`, rounded up: a caller arming a
    /// deadline must never fire before the requested time.
    u64 periods_for_nanoseconds(u64 nanoseconds);
} // namespace astia::plat::sparc_sun4m::timer
