#include <astia/mm/memory_map.hpp>

#include "test.hpp"

ASTIA_TEST(memory_map_add_and_index) {
    astia::mm::memory_map map;

    ASTIA_CHECK(map.count() == 0);

    map.add(0x100000, 0x400000, astia::mm::memory_type::usable);
    map.add(0, 0xa0000, astia::mm::memory_type::reserved);

    ASTIA_CHECK(map.count() == 2);
    ASTIA_CHECK(map[0].base == 0x100000);
    ASTIA_CHECK(map[0].size == 0x400000);
    ASTIA_CHECK(map[0].type == astia::mm::memory_type::usable);
    ASTIA_CHECK(map[1].base == 0);
    ASTIA_CHECK(map[1].type == astia::mm::memory_type::reserved);
}

ASTIA_TEST(memory_map_iteration) {
    astia::mm::memory_map map;

    map.add(1, 1, astia::mm::memory_type::usable);
    map.add(2, 2, astia::mm::memory_type::reserved);

    astia::u64 total = 0;

    for (const auto& region : map) {
        total += region.size;
    }

    ASTIA_CHECK(total == 3);
}

ASTIA_TEST(memory_map_rejects_unrepresentable_ranges) {
    astia::mm::memory_map map;

    ASTIA_CHECK(!map.try_add(0xffffffffffffffffull, 1, astia::mm::memory_type::usable));
    ASTIA_CHECK(
        !map.try_add(0xfffffffffffff000ull, 0x1000, astia::mm::memory_type::usable));
    ASTIA_CHECK(!map.try_add(0x100000, 0, astia::mm::memory_type::usable));
    ASTIA_CHECK(map.count() == 0);

    ASTIA_CHECK(map.try_add(0x100000, 0x400000, astia::mm::memory_type::usable));
    ASTIA_CHECK(map.count() == 1);

    astia::u64 end = 0;

    ASTIA_CHECK(astia::mm::region_end(map[0], end));
    ASTIA_CHECK(end == 0x500000);
    ASTIA_CHECK(!astia::mm::range_end(0xfffffffffffff000ull, 0x1000, end));
}

ASTIA_TEST(memory_map_clip_caps_regions_at_limit) {
    astia::mm::memory_map map;

    map.add(0x100000, 0x100000, astia::mm::memory_type::usable);   // below
    map.add(0x300000, 0x200000, astia::mm::memory_type::usable);   // straddles
    map.add(0x500000, 0x100000, astia::mm::memory_type::reserved); // above
    map.add(0x400000, 0x1000, astia::mm::memory_type::reserved);   // at the limit

    map.clip(0x400000);

    ASTIA_CHECK(map.count() == 2);
    ASTIA_CHECK(map[0].base == 0x100000);
    ASTIA_CHECK(map[0].size == 0x100000);
    ASTIA_CHECK(map[1].base == 0x300000);
    ASTIA_CHECK(map[1].size == 0x100000);
}

ASTIA_TEST(memory_map_ignores_overflow) {
    astia::mm::memory_map map;

    for (astia::usz i = 0; i < astia::mm::memory_map::max_regions + 10; ++i) {
        map.add(i * 4096, 4096, astia::mm::memory_type::usable);
    }

    ASTIA_CHECK(map.count() == astia::mm::memory_map::max_regions);
}

ASTIA_TEST(memory_map_coalesced_add_merges_overlap_and_adjacency) {
    astia::mm::memory_map map;

    ASTIA_CHECK(map.try_add_coalesced(0x1000, 0x1000, astia::mm::memory_type::reserved));
    ASTIA_CHECK(map.try_add_coalesced(0x3000, 0x1000, astia::mm::memory_type::reserved));
    // Bridges both earlier regions after extending on each side.
    ASTIA_CHECK(map.try_add_coalesced(0x2000, 0x1000, astia::mm::memory_type::reserved));

    ASTIA_CHECK(map.count() == 1);
    ASTIA_CHECK(map[0].base == 0x1000);
    ASTIA_CHECK(map[0].size == 0x3000);
}

ASTIA_TEST(memory_map_coalesced_add_keeps_types_apart) {
    astia::mm::memory_map map;

    ASTIA_CHECK(map.try_add_coalesced(0x1000, 0x1000, astia::mm::memory_type::usable));
    ASTIA_CHECK(map.try_add_coalesced(0x2000, 0x1000, astia::mm::memory_type::reserved));

    ASTIA_CHECK(map.count() == 2);
}

ASTIA_TEST(memory_map_coalesced_add_keeps_covering_region) {
    astia::mm::memory_map map;

    ASTIA_CHECK(map.try_add_coalesced(0x1000, 0x3000, astia::mm::memory_type::reserved));
    ASTIA_CHECK(map.try_add_coalesced(0x1800, 0x800, astia::mm::memory_type::reserved));

    ASTIA_CHECK(map.count() == 1);
    ASTIA_CHECK(map[0].base == 0x1000);
    ASTIA_CHECK(map[0].size == 0x3000);
}

ASTIA_TEST(memory_map_coalesced_add_rejects_unrepresentable_ranges) {
    astia::mm::memory_map map;

    ASTIA_CHECK(!map.try_add_coalesced(0xfffffffffffff000ull, 0x1000,
                                       astia::mm::memory_type::usable));
    ASTIA_CHECK(!map.try_add_coalesced(0x1000, 0, astia::mm::memory_type::usable));
    ASTIA_CHECK(map.count() == 0);
}

// The allocator owns frame granularity. Ingestion must pass the exact bytes
// through so a range that only partly covers a frame is not widened into one.
ASTIA_TEST(usable_without_reserved_keeps_exact_unaligned_bounds) {
    astia::mm::memory_map usable;

    usable.add(0x100, 0xf00, astia::mm::memory_type::usable);

    astia::mm::memory_map reserved;
    astia::mm::memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 1);
    ASTIA_CHECK(sanitized[0].base == 0x100);
    ASTIA_CHECK(sanitized[0].size == 0xf00);
}

ASTIA_TEST(usable_without_reserved_subtracts_unaligned_reservation_exactly) {
    astia::mm::memory_map usable;
    astia::mm::memory_map reserved;

    usable.add(0x100, 0x1000, astia::mm::memory_type::usable);
    reserved.add(0x0, 0x200, astia::mm::memory_type::reserved);

    astia::mm::memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 1);
    ASTIA_CHECK(sanitized[0].base == 0x200);
    ASTIA_CHECK(sanitized[0].size == 0xf00);
}

ASTIA_TEST(usable_without_reserved_keeps_aligned_ranges_unchanged) {
    astia::mm::memory_map usable;
    astia::mm::memory_map reserved;

    usable.add(0x1000, 0x3000, astia::mm::memory_type::usable);
    reserved.add(0x2000, 0x1000, astia::mm::memory_type::reserved);

    astia::mm::memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 2);
    ASTIA_CHECK(sanitized[0].base == 0x1000);
    ASTIA_CHECK(sanitized[0].size == 0x1000);
    ASTIA_CHECK(sanitized[1].base == 0x3000);
    ASTIA_CHECK(sanitized[1].size == 0x1000);
}

ASTIA_TEST(usable_without_reserved_keeps_sub_frame_region) {
    astia::mm::memory_map usable;

    usable.add(0x1234, 0x4c, astia::mm::memory_type::usable);

    astia::mm::memory_map reserved;
    astia::mm::memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 1);
    ASTIA_CHECK(sanitized[0].base == 0x1234);
    ASTIA_CHECK(sanitized[0].size == 0x4c);
}
