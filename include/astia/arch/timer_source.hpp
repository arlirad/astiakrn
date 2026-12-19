#pragma once

#include <astia/common.hpp>

// Shared timer-source contract between the architecture ports and the
// generic clock callers.  The policy layer (timer.hpp) converts nanoseconds
// to relative ticks, clamps every arm to the source's safe interval and
// re-reads the counter after arming; the mechanism never sees nanoseconds.
namespace astia::arch {
    /// Timer types live in `timers` because `arch::timer_source` already
    /// names the diagnostic enum of timer.hpp.
    namespace timers {
        /// One timer source: a monotonic counter plus an optional one-shot arm.
        /// The descriptor is global first; per-CPU instances come later behind
        /// the same API, so it stays copyable and fillable after construction.
        struct timer_source {
            /// Counter frequency in hertz.  0 while unknown: the platform may
            /// fill it after construction (device tree, ACPI, calibration).
            u32 frequency_hz = 0;
            /// Width mask of counter(): a contiguous low mask ((1 << bits) - 1)
            /// or ~0 for 64 bits.  A port whose hardware field is sparse
            /// normalizes inside counter() (it may shift the field down) and
            /// reports the normalized frequency.
            u64 counter_mask = ~u64{0};
            /// Largest safe relative interval for arm(), in counter ticks: half
            /// the range of the register arm() programs, which may be narrower
            /// than the counter (a 64-bit timebase with a 32-bit decrementer).
            /// 0 = no one-shot.
            u64 max_interval_ticks = 0;
            /// Per-instance state handed to every callback.  A global
            /// descriptor leaves it nullptr; per-CPU instances use it to reach
            /// their own registers.
            void* context = nullptr;
            /// Monotonic counter in the port's normalized units.  It never
            /// resets the underlying hardware counter.  It must return one
            /// consistent value: a 32-bit port reading a wider counter retries
            /// high/low/high instead of returning a torn read.
            u64 (*counter)(void* context) = nullptr;
            /// One-shot arm for `relative_ticks` (> 0).  May reload the counter
            /// and may acknowledge the interrupt, so callers re-read counter()
            /// afterwards.  Runs with the timer interrupt masked or in exception
            /// context: it must not lock or allocate.  nullptr = no one-shot.
            /// A port must not treat 0 as disarm; the policy never passes 0.
            /// It writes only bits inside counter_mask: a compare register may
            /// carry a control bit outside the count field.
            void (*arm)(void* context, u64 relative_ticks) = nullptr;
            /// Optional acknowledgement for read-to-ack sources.  When the port
            /// needs it, call it before arm().
            void (*ack)(void* context) = nullptr;
        };
    } // namespace timers

    namespace timer_detail {
        /// Number of bits in a contiguous width mask (~0 counts as 64).
        /// A sparse mask is not a width and yields 0.
        constexpr u32 mask_bits(u64 mask) {
            u32 bits = 0;

            while (mask != 0) {
                if ((mask & 1) == 0)
                    return 0;

                ++bits;

                mask >>= 1;
            }

            return bits;
        }

        /// Interpret the low `bits` of `value` as a two's-complement number.
        /// No bits means no representable value.
        constexpr i64 signed_value(u64 value, u32 bits) {
            if (bits == 0)
                return 0;

            if (bits >= 64)
                return static_cast<i64>(value);

            const u64 width_mask = (u64{1} << bits) - 1;
            const u64 sign       = u64{1} << (bits - 1);
            const u64 narrowed   = value & width_mask;

            return static_cast<i64>((narrowed ^ sign) - sign);
        }
    } // namespace timer_detail

    /// True when `mask` is a usable counter width: a contiguous low mask
    /// ((1 << bits) - 1) or ~0.
    constexpr bool timer_mask_valid(u64 mask) {
        return (mask & (mask + 1)) == 0;
    }

    /// Wrap-safe difference a - b in the source's width: positive when a is
    /// ahead of b, negative when it is behind, unambiguous for intervals
    /// shorter than half the range.  `counter_mask` must satisfy
    /// timer_mask_valid(); a degenerate mask yields a zero delta.
    constexpr i64 timer_delta(u64 a, u64 b, u64 counter_mask) {
        return timer_detail::signed_value(a - b, timer_detail::mask_bits(counter_mask));
    }

    /// True when `now` has reached (or passed) `deadline`.
    constexpr bool timer_deadline_reached(u64 now, u64 deadline, u64 counter_mask) {
        return timer_delta(now, deadline, counter_mask) >= 0;
    }

    /// Relative arm interval from `now` to an absolute `deadline`, in the
    /// source's width.  Callers check timer_deadline_reached() first; a
    /// deadline that already passed must fire immediately rather than arm.
    /// The result is always at least 1, because ports must not read 0 as a
    /// disarm.
    constexpr u64 timer_relative_ticks(u64 now, u64 deadline, u64 counter_mask) {
        const u64 delta = (deadline - now) & counter_mask;

        return delta == 0 ? 1 : delta;
    }

    /// Largest interval the source can be armed with: the port's arm bound,
    /// capped at one less than half the counter range so the signed delta
    /// stays unambiguous.  0 when the source has no one-shot.
    constexpr u64 timer_max_interval(const timers::timer_source& source) {
        if (source.arm == nullptr || source.max_interval_ticks == 0)
            return 0;

        const u32 bits = timer_detail::mask_bits(source.counter_mask);
        if (bits == 0)
            return 0;

        const u64 half    = bits >= 64 ? (u64{1} << 63) : (u64{1} << (bits - 1));
        const u64 longest = half - 1;
        const u64 bound   = source.max_interval_ticks;

        return bound < longest ? bound : longest;
    }

    /// Ticks to nanoseconds, rounded down: the nanosecond value never
    /// exceeds the exact elapsed time.  False when the frequency is unknown
    /// or the result would overflow.
    constexpr bool timer_ticks_to_ns(u64 ticks, u32 frequency_hz, u64& ns) {
        if (frequency_hz == 0)
            return false;

        const u64 frequency = frequency_hz;
        const u64 whole     = ticks / frequency;

        if (whole > ~u64{0} / nanoseconds_per_second)
            return false;

        const u64 whole_ns = whole * nanoseconds_per_second;
        const u64 part_ns  = ((ticks % frequency) * nanoseconds_per_second) / frequency;

        if (whole_ns > ~u64{0} - part_ns)
            return false;

        ns = whole_ns + part_ns;

        return true;
    }

    /// Nanoseconds to ticks, rounded up: a caller arming a deadline must
    /// never fire before the nanosecond value it asked for.  The inverse
    /// conversion rounds down, so a round trip brackets the exact time
    /// (ticks -> ns -> ticks may lose a tick, ns -> ticks -> ns never
    /// undershoots ns) instead of cancelling exactly.  False when the
    /// frequency is unknown or the result would overflow.
    constexpr bool timer_ns_to_ticks(u64 ns, u32 frequency_hz, u64& ticks) {
        if (frequency_hz == 0)
            return false;

        const u64 frequency = frequency_hz;
        const u64 whole     = ns / nanoseconds_per_second;
        const u64 remainder = ns % nanoseconds_per_second;

        if (whole > ~u64{0} / frequency)
            return false;

        const u64 whole_ticks = whole * frequency;
        // remainder < 1e9 and frequency < 2^32, so the product fits in 64
        // bits.  ceil(x / 1e9) is written as (x - 1) / 1e9 + 1 for x > 0: it
        // is exact and never adds 1e9 - 1 to the product.
        const u64 scaled = remainder * frequency;
        const u64 part   = scaled == 0 ? 0 : (scaled - 1) / nanoseconds_per_second + 1;

        if (whole_ticks > ~u64{0} - part)
            return false;

        ticks = whole_ticks + part;

        return true;
    }
} // namespace astia::arch
