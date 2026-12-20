#include "dl/dl_address_space.hpp"
#include "support/test.hpp"

namespace {
    using astia::operator""_mib;
    using astia::u32;
    using astia::u64;
    using astia::dl::detail::address_extent;
    using astia::dl::detail::address_range_allocator;

    constexpr u64 alignment = 2_mib;
    constexpr u64 low       = 0x00007f0000000000ull;
    constexpr u64 high      = low + alignment * 64;
    constexpr u32 max_live  = 8;

    using allocator = address_range_allocator<max_live>;

    constexpr bool disjoint(address_extent a, address_extent b) {
        return a.base >= b.end() || b.base >= a.end();
    }
} // namespace

ASTIA_TEST(dl_address_reuses_a_non_lifo_hole) {
    allocator space{low, high, alignment};

    const auto a = space.reserve(alignment);
    const auto b = space.reserve(alignment);
    const auto c = space.reserve(alignment);

    ASTIA_CHECK(a.valid() && b.valid() && c.valid());
    ASTIA_CHECK(a.base == low);
    ASTIA_CHECK(b.base == low + alignment);
    ASTIA_CHECK(c.base == low + 2 * alignment);

    const u64 peak = space.high_water();

    ASTIA_CHECK(peak == low + 3 * alignment);
    ASTIA_CHECK(space.release(b));

    const auto d = space.reserve(alignment);

    ASTIA_CHECK(d.valid());
    ASTIA_CHECK(d.base == b.base);
    ASTIA_CHECK(space.high_water() == peak);

    ASTIA_CHECK(space.release(a));
    ASTIA_CHECK(space.release(c));
    ASTIA_CHECK(space.high_water() <= peak);

    const auto e = space.reserve(alignment);
    const auto f = space.reserve(alignment);

    ASTIA_CHECK(e.valid() && f.valid());
    ASTIA_CHECK(e.base == low);
    ASTIA_CHECK(f.base == low + 2 * alignment);
    ASTIA_CHECK(space.high_water() <= peak);
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_small_gap_fits_two_images) {
    // A10 layout: a 3 MiB dynamic-image gap.  With the old fixed 2 MiB
    // alignment the first reservation consumed 2 MiB and libc could not fit;
    // 64 KiB alignment keeps both images inside the gap.
    constexpr u64 small_alignment = 0x10000;
    constexpr u64 small_low       = 0x00800000;
    constexpr u64 small_high      = small_low + 3_mib;

    address_range_allocator<8> space{small_low, small_high, small_alignment};

    const auto first = space.reserve(286720);

    ASTIA_CHECK(first.valid());
    ASTIA_CHECK(first.base == small_low);
    ASTIA_CHECK(first.span == 0x50000);

    const auto second = space.reserve(1187840);

    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(second.base == first.end());
    ASTIA_CHECK(second.span == 0x130000);
    ASTIA_CHECK(second.end() <= small_high);
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_coalesces_adjacent_holes) {
    allocator space{low, high, alignment};

    const auto a = space.reserve(alignment);
    const auto b = space.reserve(alignment);
    const auto c = space.reserve(alignment);

    ASTIA_CHECK(a.valid() && b.valid() && c.valid());

    ASTIA_CHECK(space.release(b));
    ASTIA_CHECK(space.release(a));

    ASTIA_CHECK(space.hole_count() == 1);

    const auto merged = space.hole(0);

    ASTIA_CHECK(merged.base == low);
    ASTIA_CHECK(merged.span == 2 * alignment);

    const auto d = space.reserve(2 * alignment);

    ASTIA_CHECK(d.valid());
    ASTIA_CHECK(d.base == low);
    ASTIA_CHECK(d.end() == c.base);
    ASTIA_CHECK(space.high_water() == low + 3 * alignment);

    ASTIA_CHECK(space.release(c));
    ASTIA_CHECK(space.high_water() == low + 2 * alignment);
    ASTIA_CHECK(space.release(d));
    ASTIA_CHECK(space.high_water() == low);
    ASTIA_CHECK(space.hole_count() == 0);
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_falls_back_to_high_water_when_a_hole_is_too_small) {
    allocator space{low, high, alignment};

    const auto a = space.reserve(alignment);
    const auto b = space.reserve(alignment);
    const auto c = space.reserve(alignment);

    ASTIA_CHECK(a.valid() && b.valid() && c.valid());
    ASTIA_CHECK(space.release(b));

    ASTIA_CHECK(space.hole_count() == 1);

    const auto d = space.reserve(2 * alignment);

    ASTIA_CHECK(d.valid());
    ASTIA_CHECK(d.base == c.end());
    ASTIA_CHECK(space.high_water() == low + 5 * alignment);
    ASTIA_CHECK(space.hole_count() == 1);

    ASTIA_CHECK(space.release(d));
    ASTIA_CHECK(space.high_water() == low + 3 * alignment);

    const auto e = space.reserve(alignment);

    ASTIA_CHECK(e.valid());
    ASTIA_CHECK(e.base == b.base);
    ASTIA_CHECK(space.high_water() == low + 3 * alignment);
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_failed_reservation_does_not_consume_range) {
    address_range_allocator<1> space{low, low + alignment, alignment};

    const auto a = space.reserve(alignment);

    ASTIA_CHECK(a.valid());

    const u64 peak = space.high_water();

    const auto too_big = space.reserve(alignment);

    ASTIA_CHECK(!too_big.valid());
    ASTIA_CHECK(space.high_water() == peak);

    const auto beyond_range = space.reserve(4 * alignment);

    ASTIA_CHECK(!beyond_range.valid());
    ASTIA_CHECK(space.high_water() == peak);

    ASTIA_CHECK(space.release(a));
    ASTIA_CHECK(space.high_water() == low);
    ASTIA_CHECK(space.hole_count() == 0);
    ASTIA_CHECK(space.live_count() == 0);
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_load_failure_releases_the_reservation) {
    allocator space{low, high, alignment};

    const u64 start = space.high_water();

    const auto reservation = space.reserve(3 * alignment);

    ASTIA_CHECK(reservation.valid());
    ASTIA_CHECK(space.high_water() == start + 3 * alignment);

    ASTIA_CHECK(space.release(reservation));
    ASTIA_CHECK(space.high_water() == start);
    ASTIA_CHECK(space.hole_count() == 0);
    ASTIA_CHECK(!space.release(reservation));
    ASTIA_CHECK(space.invariant_holds());
}

ASTIA_TEST(dl_address_non_lifo_churn_stays_bounded) {
    allocator space{low, high, alignment};

    constexpr u32 slots = 3;

    address_extent live[slots]{};

    for (u32 i = 0; i < slots; ++i) {
        live[i] = space.reserve(alignment);

        ASTIA_CHECK(live[i].valid());
    }

    const u64 peak = space.high_water();

    for (u32 i = 0; i < 512; ++i) {
        const u32 slot = i % slots;

        ASTIA_CHECK(space.release(live[slot]));

        const auto replacement = space.reserve(alignment);

        ASTIA_CHECK(replacement.valid());
        ASTIA_CHECK(replacement.base >= low && replacement.end() <= peak);

        live[slot] = replacement;

        ASTIA_CHECK(space.invariant_holds());
    }

    ASTIA_CHECK(space.high_water() == peak);
}

ASTIA_TEST(dl_address_reservations_never_overlap_live_images) {
    allocator space{low, high, alignment};

    address_extent live[max_live]{};

    for (u32 i = 0; i < max_live; ++i) {
        live[i] = space.reserve(alignment);

        ASTIA_CHECK(live[i].valid());

        for (u32 j = 0; j < i; ++j) {
            ASTIA_CHECK(disjoint(live[i], live[j]));
        }
    }

    const u64 peak = space.high_water();

    ASTIA_CHECK(!space.reserve(alignment).valid());
    ASTIA_CHECK(space.high_water() == peak);

    for (u32 i = 0; i < max_live; i += 2) {
        ASTIA_CHECK(space.release(live[i]));
    }

    const u64 hole = space.hole(0).base;

    const auto reused = space.reserve(alignment);

    ASTIA_CHECK(reused.valid());
    ASTIA_CHECK(reused.base == hole);

    for (u32 i = 1; i < max_live; i += 2) {
        ASTIA_CHECK(disjoint(reused, live[i]));
    }

    ASTIA_CHECK(space.invariant_holds());
}
