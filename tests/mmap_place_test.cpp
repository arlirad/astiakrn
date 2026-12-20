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
    using astia::proc::placement_probe_pages;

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

        busy.base  = 0x20000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();

        u64 placed = place_mapping(
            &busy, 0, want, ceiling, 0, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == busy.base - want);
    }

    ASTIA_TEST(mmap_place_skips_a_hole_below_the_riscv32_floor) {
        mmap_region busy{};

        busy.base  = 0x20000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();

        u64 placed = place_mapping(
            &busy, 0, want, ceiling, policy::mmap_floor, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        ASTIA_CHECK(placed == 0);
    }

    ASTIA_TEST(mmap_place_ignores_a_below_floor_hint) {
        mmap_region busy{};

        busy.base  = 0x20000000;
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

    ASTIA_TEST(mmap_place_checks_every_page_of_a_larger_range) {
        constexpr u64 base  = 0x40000000;
        constexpr u64 pages = 128;

        ASTIA_CHECK(!pages_absent(base, pages * page, page,
                                  [](u64 at) { return at == base + 64 * page; }));
        ASTIA_CHECK(pages_absent(base, pages * page, page, [](u64) { return false; }));
    }

    ASTIA_TEST(mmap_place_probes_the_page_holding_the_last_byte) {
        constexpr u64 base = 0x40000000;

        // want is not a page multiple: the final partial page still counts.
        ASTIA_CHECK(!pages_absent(base, page + 1, page,
                                  [](u64 at) { return at == base + page; }));
        ASTIA_CHECK(pages_absent(base, page + 1, page,
                                 [](u64 at) { return at == base + 2 * page; }));
        ASTIA_CHECK(pages_absent(base, 0, page, [](u64) { return true; }));
    }

    ASTIA_TEST(mmap_place_bounds_the_page_probe) {
        constexpr u64 base       = 0x40000000;
        constexpr u64 span_pages = placement_probe_pages + 16;

        u64 probes = 0;

        ASTIA_CHECK(pages_absent(base, span_pages * page, page, [&](u64) {
            ++probes;

            return false;
        }));

        // The capped scan plus the final page, not the whole span.
        ASTIA_CHECK(probes == placement_probe_pages + 1);
    }

    ASTIA_TEST(mmap_place_probes_past_the_cap_only_at_the_end) {
        constexpr u64 base       = 0x40000000;
        constexpr u64 span_pages = placement_probe_pages + 16;

        // The documented tradeoff: a mapping past the cap is not probed...
        ASTIA_CHECK(pages_absent(base, span_pages * page, page, [](u64 at) {
            return at == base + placement_probe_pages * page;
        }));

        // ...but the final page of a capped span is.
        ASTIA_CHECK(!pages_absent(base, span_pages * page, page, [](u64 at) {
            return at == base + (span_pages - 1) * page;
        }));
    }

    ASTIA_TEST(mmap_place_rejects_a_malformed_span) {
        // A wrapping range and a zero page size are malformed requests, not
        // free space - `mapped` is never consulted.
        constexpr u64 top = ~u64{0} - page + 1;

        ASTIA_CHECK(!pages_absent(top, 2 * page, page, [](u64) { return false; }));
        ASTIA_CHECK(!pages_absent(0x40000000, page, 0, [](u64) { return false; }));
    }

    ASTIA_TEST(mmap_place_ignores_a_wrapping_hint) {
        mmap_region busy{};

        busy.base  = 0x20000000;
        busy.pages = 0x10;

        const u64 ceiling = busy.end();
        const u64 hint    = ~u64{0} - page + 1;

        const u64 placed = place_mapping(
            &busy, hint, want, ceiling, 0, page,
            [&](u64 at) { return overlaps(&busy, at, want); }, available);

        // hint + want wraps, so the hint is ignored and the hole below wins.
        ASTIA_CHECK(placed != hint);
        ASTIA_CHECK(placed == busy.base - want);
    }

    ASTIA_TEST(mmap_place_slot_query_skips_absent_slots) {
        // A span far beyond the page budget: every slot is reported absent,
        // so the page probe only runs for the exact final page.
        u64 mapped_calls = 0;
        u64 slot_calls   = 0;

        const bool absent = pages_absent(
            0x40000000, 64 * 0x100000, page,
            [&](u64) {
                ++mapped_calls;

                return false;
            },
            4,
            [&](u64) {
                ++slot_calls;

                return 0x400000;
            });

        ASTIA_CHECK(absent);
        ASTIA_CHECK(slot_calls > 0);
        ASTIA_CHECK(mapped_calls == 0); // skipped slots spend no page budget
    }

    ASTIA_TEST(mmap_place_slot_query_scans_past_the_budget) {
        // Everything below 0x43000000 is in absent slots; a rejecting page
        // sits there, far beyond a four-page budget.  The scan must reach it.
        u64 mapped_calls = 0;

        const bool absent = pages_absent(
            0x40000000, 64 * 0x100000, page,
            [&](u64 page) {
                ++mapped_calls;

                return page == 0x43000000;
            },
            4, [&](u64 page) { return page < 0x43000000 ? 0x43000000 - page : u64{0}; });

        ASTIA_CHECK(!absent);
        ASTIA_CHECK(mapped_calls >= 1);
    }

    ASTIA_TEST(mmap_place_slot_query_rejects_when_the_budget_stops_present) {
        // No absent slot: once the page budget is spent the rest of the span
        // may hold translations the probe cannot inspect (device or heap
        // windows are not described by VMAs), so placement is refused instead
        // of accepted on the strength of the final page alone.
        u64 mapped_calls = 0;

        const bool absent = pages_absent(
            0x40000000, 64 * 0x100000, page,
            [&](u64) {
                ++mapped_calls;

                return false;
            },
            4, [&](u64) { return u64{0}; });

        ASTIA_CHECK(!absent);
        ASTIA_CHECK(mapped_calls == 4);
    }
} // namespace

ASTIA_TEST(mmap_place_span_fits_below) {
    ASTIA_CHECK(astia::proc::span_fits_below(0x80000000ull, 0x1000));
    ASTIA_CHECK(astia::proc::span_fits_below(0x80000000ull, ~u64{0} - 0x80000000ull));
    ASTIA_CHECK(
        !astia::proc::span_fits_below(0x80000000ull, ~u64{0} - 0x80000000ull + 1));
    ASTIA_CHECK(astia::proc::span_fits_below(~u64{0}, 0));
    ASTIA_CHECK(!astia::proc::span_fits_below(~u64{0}, 1));
}

ASTIA_TEST(mmap_place_pages_fit_in_bytes) {
    ASTIA_CHECK(!astia::proc::pages_fit_in_bytes(1, 0));
    ASTIA_CHECK(astia::proc::pages_fit_in_bytes(0xffffffffull, 4096));
    ASTIA_CHECK(!astia::proc::pages_fit_in_bytes(0x10000000000000ull, 4096));
    ASTIA_CHECK(astia::proc::pages_fit_in_bytes(0xfffffffffffffull, 4096));
    ASTIA_CHECK(astia::proc::pages_fit_in_bytes(~u64{0}, 1));
}

// The debug contract trap in place_mapping (unsorted, overlapping or
// unaligned regions) is only exercised by real corruption: a host test
// cannot catch the trap without aborting the whole test binary.

ASTIA_TEST(mmap_place_steps_below_an_occupied_slice) {
    mmap_region busy{};

    busy.base  = 0x20000000;
    busy.pages = 0x10;

    const u64 ceiling = busy.end();
    const u64 blocked = busy.base - want;

    // The top slice of the only fitting hole ends on a translated page;
    // the slice one page lower is free and must be chosen.
    u64 placed = place_mapping(
        &busy, 0, want, ceiling, 0, page,
        [&](u64 at) { return overlaps(&busy, at, want); },
        [&](u64 at) { return at != blocked; });

    ASTIA_CHECK(placed == blocked - page);
}

ASTIA_TEST(mmap_place_abandons_a_hole_after_the_bounded_walk) {
    mmap_region busy{};

    busy.base  = 0x20000000;
    busy.pages = 0x10;

    const u64 ceiling = busy.end();
    const u64 blocked_from =
        busy.base - static_cast<u64>(astia::proc::placement_candidate_attempts) * page;

    // Every candidate the bounded walk tries is occupied: the hole is
    // abandoned instead of probing it without limit.
    u64 placed = place_mapping(
        &busy, 0, want, ceiling, 0, page,
        [&](u64 at) { return overlaps(&busy, at, want); },
        [&](u64 at) { return at < blocked_from; });

    ASTIA_CHECK(placed == 0);
}

ASTIA_TEST(mmap_place_slot_query_accepts_when_the_budget_stops_at_a_slot_edge) {
    // The budget is spent exactly on the first (present) slot; every later
    // slot is absent, so the span is accepted - the rejection is not
    // over-broad.
    u64 mapped_calls = 0;

    const bool absent = pages_absent(
        0x40000000, 8 * 0x100000, page,
        [&](u64) {
            ++mapped_calls;

            return false;
        },
        1024,
        [&](u64 at) {
            if (at < 0x40400000)
                return u64{0};

            const u64 slot_end = ((at >> 22) + 1) << 22;

            return slot_end - at;
        });

    ASTIA_CHECK(absent);
    ASTIA_CHECK(mapped_calls == 1024);
}
