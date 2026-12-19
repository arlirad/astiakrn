#include <astia/arch/timer_source.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u64 mask16 = 0xffff;
    constexpr u64 mask22 = 0x3fffff;
    constexpr u64 mask32 = 0xffffffff;
    constexpr u64 mask64 = ~u64{0};

    void dummy_arm(void*, u64) {}
} // namespace

ASTIA_TEST(timer_delta_is_wrap_safe) {
    ASTIA_CHECK(arch::timer_delta(5, 3, mask64) == 2);
    ASTIA_CHECK(arch::timer_delta(3, 5, mask64) == -2);

    // 32-bit wrap: 0xfffffff0 is 32 ticks behind 0x10.
    ASTIA_CHECK(arch::timer_delta(0xfffffff0u, 0x10u, mask32) == -32);
    ASTIA_CHECK(arch::timer_delta(0x10u, 0xfffffff0u, mask32) == 32);

    // 16-bit PIT wrap and the normalized 22-bit Slavio view.
    ASTIA_CHECK(arch::timer_delta(0x0005u, 0xfffbu, mask16) == 10);
    ASTIA_CHECK(arch::timer_delta(0x000001u, 0x3fffffu, mask22) == 2);
}

ASTIA_TEST(timer_deadline_reached_handles_wrap) {
    ASTIA_CHECK(arch::timer_deadline_reached(0x10u, 0x10u, mask32));
    ASTIA_CHECK(!arch::timer_deadline_reached(0xfffffff0u, 0x10u, mask32));
    ASTIA_CHECK(arch::timer_deadline_reached(0x10u, 0xfffffff0u, mask32));
    ASTIA_CHECK(!arch::timer_deadline_reached(9, 10, mask64));

    // Exactly half a range is ambiguous: the signed delta cannot tell
    // "ahead" from "behind", so neither direction counts as reached.  That
    // is why timer_max_interval() stays one tick below the half range.
    ASTIA_CHECK(!arch::timer_deadline_reached(0, 0x80000000u, mask32));
    ASTIA_CHECK(!arch::timer_deadline_reached(0x80000000u, 0, mask32));
}

ASTIA_TEST(timer_max_interval_respects_both_widths) {
    arch::timers::timer_source source{};

    ASTIA_CHECK(arch::timer_max_interval(source) == 0);

    source.arm                = dummy_arm;
    source.max_interval_ticks = 0x7fffffffu;

    source.counter_mask = mask64;

    ASTIA_CHECK(arch::timer_max_interval(source) == 0x7fffffffu);

    // The 16-bit counter caps at half its range even when arm() is wider.
    source.counter_mask = mask16;

    ASTIA_CHECK(arch::timer_max_interval(source) == 0x7fffu);

    // A narrow arm bound wins over a wide counter.
    source.counter_mask       = mask64;
    source.max_interval_ticks = 0x100;

    ASTIA_CHECK(arch::timer_max_interval(source) == 0x100u);

    // The sun4i PIT advertises the arm register's half range; the policy
    // caps it at one less so the signed delta stays unambiguous.
    source.counter_mask       = mask32;
    source.max_interval_ticks = 0x80000000u;

    ASTIA_CHECK(arch::timer_max_interval(source) == 0x7fffffffu);
}

ASTIA_TEST(timer_tick_nanosecond_conversions) {
    u64 ns = 0;

    ASTIA_CHECK(arch::timer_ticks_to_ns(3, 10'000'000, ns));
    ASTIA_CHECK(ns == 300);
    ASTIA_CHECK(arch::timer_ticks_to_ns(625, 62'500'000, ns));
    ASTIA_CHECK(ns == 10'000);

    u64 ticks = 0;

    ASTIA_CHECK(arch::timer_ns_to_ticks(300, 10'000'000, ticks));
    ASTIA_CHECK(ticks == 3);
    ASTIA_CHECK(arch::timer_ns_to_ticks(301, 10'000'000, ticks));
    ASTIA_CHECK(ticks == 4);
    ASTIA_CHECK(arch::timer_ns_to_ticks(10'000, 62'500'000, ticks));
    ASTIA_CHECK(ticks == 625);

    ASTIA_CHECK(!arch::timer_ticks_to_ns(1, 0, ns));
    ASTIA_CHECK(!arch::timer_ns_to_ticks(1, 0, ticks));
    ASTIA_CHECK(!arch::timer_ticks_to_ns(~u64{0}, 1, ns));
}

ASTIA_TEST(timer_ns_to_ticks_rounds_up_and_brackets) {
    constexpr u32 frequency = 24'000'000; // sun4i PIT clock

    u64 ticks = 0;

    // Exact multiples convert exactly: 125 ns is exactly 3 ticks.
    ASTIA_CHECK(arch::timer_ns_to_ticks(0, frequency, ticks));
    ASTIA_CHECK(ticks == 0);
    ASTIA_CHECK(arch::timer_ns_to_ticks(125, frequency, ticks));
    ASTIA_CHECK(ticks == 3);

    // A fraction of a tick rounds up, never down: arming a deadline early
    // would fire before it is due.
    ASTIA_CHECK(arch::timer_ns_to_ticks(41, frequency, ticks));
    ASTIA_CHECK(ticks == 1);
    ASTIA_CHECK(arch::timer_ns_to_ticks(42, frequency, ticks));
    ASTIA_CHECK(ticks == 2);
    ASTIA_CHECK(arch::timer_ns_to_ticks(126, frequency, ticks));
    ASTIA_CHECK(ticks == 4);

    // The inverse rounds down, so the round trip brackets the request:
    // it may overshoot by less than a tick, never undershoot.
    for (const u64 ns : {1ull, 41ull, 42ull, 125ull, 1'000'000'001ull}) {
        ASTIA_CHECK(arch::timer_ns_to_ticks(ns, frequency, ticks));

        u64 back = 0;

        ASTIA_CHECK(arch::timer_ticks_to_ns(ticks, frequency, back));
        ASTIA_CHECK(back >= ns);
    }
}

ASTIA_TEST(timer_source_passes_context_to_callbacks) {
    u64 value = 0;

    arch::timers::timer_source source{};

    source.context = &value;
    source.counter = [](void* context) { return *static_cast<u64*>(context); };
    source.arm = [](void* context, u64 ticks) { *static_cast<u64*>(context) = ticks; };

    value = 42;

    ASTIA_CHECK(source.counter(source.context) == 42);

    source.arm(source.context, 7);

    ASTIA_CHECK(value == 7);
}

ASTIA_TEST(timer_mask_must_be_contiguous) {
    ASTIA_CHECK(arch::timer_mask_valid(mask16));
    ASTIA_CHECK(arch::timer_mask_valid(mask32));
    ASTIA_CHECK(arch::timer_mask_valid(mask64));
    ASTIA_CHECK(!arch::timer_mask_valid(0x7ffffe00u));

    // A sparse or empty mask has no width: the delta degenerates to 0.
    ASTIA_CHECK(arch::timer_delta(5, 3, 0x7ffffe00u) == 0);
    ASTIA_CHECK(arch::timer_delta(5, 3, 0) == 0);
}

ASTIA_TEST(timer_conversion_overflow_boundaries) {
    constexpr u64 largest_whole = ~u64{0} / 1'000'000'000;

    u64 ns = 0;

    ASTIA_CHECK(arch::timer_ticks_to_ns(largest_whole, 1, ns));
    ASTIA_CHECK(!arch::timer_ticks_to_ns(largest_whole + 1, 1, ns));

    u64 ticks = 0;

    ASTIA_CHECK(!arch::timer_ns_to_ticks(~u64{0}, 2'000'000'000, ticks));
}
