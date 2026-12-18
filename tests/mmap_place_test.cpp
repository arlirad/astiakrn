#include "../include/arch/riscv32/astia/arch/user_layout.hpp"
#include "../src/proc/mmap_place.hpp"
#include "support/test.hpp"

// Placement floor coverage for the riscv32 TLS arena: mmap must never take a
// hole below `mmap_floor`, while internal mappings (floor 0) keep the whole
// low half - including the stack window below the arena.
namespace {
    using namespace astia;
    using astia::proc::mmap_region;
    using astia::proc::pages_absent;
    using astia::proc::place_mapping;

    using policy = arch::riscv32::user_layout_policy;

    constexpr u64 page = 0x1000;
    constexpr u64 want = page;

    constexpr bool available(u64 at) {
        return at != 0;
    }

    bool overlaps(mmap_region* list, u64 at, u64 bytes) {
        for (mmap_region* it = list; it != nullptr; it = it->next) {
            if (at < it->end() && it->base < at + bytes)
                return true;
        }

        return false;
    }

    ASTIA_TEST(mmap_place_uses_a_hole_below_without_a_floor) {
        // One busy region; the only hole that fits is below it, which is
        // exactly where the stack window lives.
        mmap_region busy{};

        busy.base  = 0x40000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();

        u64 placed = place_mapping(
            &busy, 0, want, ceiling, 0, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == busy.base - want);
    }

    ASTIA_TEST(mmap_place_skips_a_hole_below_the_riscv32_floor) {
        mmap_region busy{};

        busy.base  = 0x40000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();

        u64 placed = place_mapping(
            &busy, 0, want, ceiling, policy::mmap_floor, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == 0);
    }

    ASTIA_TEST(mmap_place_ignores_a_below_floor_hint) {
        mmap_region busy{};

        busy.base  = 0x40000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();
        const u64 hint    = busy.base - want;

        u64 placed = place_mapping(
            &busy, hint, want, ceiling, 0, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == hint);

        placed = place_mapping(
            &busy, hint, want, ceiling, policy::mmap_floor, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == 0);
    }

    ASTIA_TEST(mmap_place_checks_every_page_of_a_range) {
        // Exactly one page in the middle of the span is mapped: the ends are
        // free, so an ends-only check would hand the range out.
        constexpr u64 base = 0x40000000;
        constexpr u64 hole = base + page;

        const auto mapped = [](u64 at) { return at == hole; };

        ASTIA_CHECK(!pages_absent(base, 3 * page, page, mapped));
        ASTIA_CHECK(pages_absent(base, page, page, mapped));
        ASTIA_CHECK(pages_absent(hole + page, page, page, mapped));
        ASTIA_CHECK(pages_absent(base, 3 * page, page, [](u64) { return false; }));
    }
} // namespace
