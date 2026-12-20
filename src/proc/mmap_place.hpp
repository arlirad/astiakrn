#pragma once

#include <astia/common.hpp>

#include "mmap_region.hpp"

namespace astia::proc {
    /// Page-aligned candidates probed per hole before the hole is abandoned.
    ///
    /// The top slice of a hole can be rejected by a single translated page
    /// that no VMA describes (a guard or a leftover entry just below the next
    /// mapping), while the slice one or two pages lower is free.  A rejected
    /// probe is cheap - it stops at the first translated page - so a small
    /// bounded walk keeps one hole from costing unbounded probes while still
    /// getting past such an obstacle.
    inline constexpr u32 placement_candidate_attempts = 8;

    /// Top-down placement over a base-sorted VMA list.
    ///
    /// An aligned, free hint wins - a busy or below-floor hint is ignored,
    /// Linux-style, because a hint is advisory.  Otherwise the highest hole
    /// that fits between `floor` and `ceiling` is returned; first-fit from
    /// the top keeps MORECORE-style growth monotonic.  `floor` is a hard
    /// lower bound for placement (riscv32 passes the TLS arena floor so mmap
    /// pressure cannot consume the arena); 0 means no floor and the whole
    /// low half is usable.  0 = no room.
    ///
    /// `overlaps(at)` reports whether [at, at+want) hits a VMA and
    /// `available(at)` whether the span's ends may be handed out (page
    /// tables, the ring window); both close over the caller's state.
    template <typename Overlaps, typename Available>
    u64 place_mapping(mmap_region* list, u64 hint, u64 want, u64 ceiling, u64 floor,
                      u64 page_bytes, Overlaps&& overlaps, Available&& available) {
#ifndef NDEBUG
        // Contract check: the hole walk below (and every overlap probe)
        // assumes the list is base-sorted and non-overlapping.  A violation
        // would silently place a mapping inside a live one, so trap on it.
        u64 previous_end = 0;

        for (mmap_region* it = list; it != nullptr; it = it->next) {
            // The placement arithmetic below works in whole pages, so the
            // boundaries must be page-aligned as well as ordered.
            if (it->base < previous_end || it->end() < it->base ||
                (it->base % page_bytes) != 0 || (it->end() % page_bytes) != 0)
                __builtin_trap();

            previous_end = it->end();
        }
#endif

        if (hint != 0 && (hint % page_bytes) == 0 && hint >= floor &&
            hint + want >= hint && hint + want <= ceiling && !overlaps(hint) &&
            available(hint))
            return hint;

        // Each hole - [previous end, this base), the last one running to the
        // ceiling - is searched from its top slice downwards, a bounded number
        // of pages.  Keeping the lowest hole that yields a slice preserves
        // first-fit-from-the-top and can never hand out an address a live
        // mapping already occupies.
        auto search_hole = [&](u64 hole_lower, u64 hole_upper) -> u64 {
            if (hole_upper < hole_lower || hole_upper - hole_lower < want)
                return 0;

            u64 candidate = hole_upper - want;

            for (u32 attempt = 0; attempt < placement_candidate_attempts; ++attempt) {
                if (available(candidate))
                    return candidate;

                if (candidate < hole_lower + page_bytes)
                    return 0;

                candidate -= page_bytes;
            }

            return 0;
        };

        u64 best  = 0;
        u64 lower = floor;

        for (mmap_region* it = list; it != nullptr; it = it->next) {
            const u64 upper = it->base < ceiling ? it->base : ceiling;

            if (const u64 slice = search_hole(lower, upper); slice != 0)
                best = slice;

            lower = it->end();
        }

        if (const u64 slice = search_hole(lower, ceiling); slice != 0)
            best = slice;

        return best;
    }

    /// Pages one placement candidate probes against the page tables.
    ///
    /// Placement holds `_mmap_lock` while it probes, and every probe is a
    /// page-table walk, so an unbounded span - a 4 GiB request is a million
    /// pages - would pin the lock for an unbounded time.  Inside the user
    /// arena every translation is owned by a VMA or by the AIO ring window:
    /// the caller checks the ring window and the VMA list for overlap before
    /// probing, so beyond this cap the probe is defence in depth against a
    /// stale entry, not the authority on what is free.  The cap is a
    /// judgement call, not a hardware bound: 16 Ki pages (64 MiB at the
    /// 4 KiB geometry) keeps one hold to at most 16 Ki probes while covering
    /// the kernel's ordinary mappings (stack, TLS, image segments) exactly.
    inline constexpr u64 placement_probe_pages = u64{1} << 14;

    /// A span of `want` bytes placed below `ceiling` must not wrap the
    /// address space: the placement hint check and the page probe both do
    /// `at + offset` arithmetic on it.
    inline constexpr bool span_fits_below(u64 ceiling, u64 want) {
        return want <= ~u64{0} - ceiling;
    }

    /// Converting a page count to bytes must not wrap before placement and
    /// rlimit accounting see it.
    inline constexpr bool pages_fit_in_bytes(u64 pages, u64 page_bytes) {
        return page_bytes != 0 && pages <= ~u64{0} / page_bytes;
    }

    /// True when no page of [at, at + want) is reported mapped by
    /// `mapped(page)`.  Placement must not hand out a span with a mapped
    /// page: a range whose first and last pages are free can still straddle
    /// one mapped page, and handing it out would make the mapping fail
    /// halfway (or, for a lazy region, reserve a page another owner already
    /// translates).
    ///
    /// The probe is bounded: up to `probe_limit` pages from the start plus
    /// the final page of a longer span (see `placement_probe_pages`).  A
    /// range that wraps the address space is never absent, and neither is one
    /// whose page size is zero - both are malformed requests, not free space.
    template <typename Mapped>
    bool pages_absent(u64 at, u64 want, u64 page_bytes, Mapped&& mapped,
                      u64 probe_limit = placement_probe_pages) {
        if (want == 0)
            return true;

        if (page_bytes == 0 || at > ~u64{0} - want)
            return false;

        // ceil(want / page_bytes) without overflow: want is nonzero and the
        // last page may be partial.
        const u64 pages  = (want - 1) / page_bytes + 1;
        const u64 probes = pages < probe_limit ? pages : probe_limit;

        for (u64 index = 0; index < probes; ++index) {
            // index < pages, so index * page_bytes < want and the offsets
            // below cannot wrap past `at + want`.
            if (mapped(at + index * page_bytes))
                return false;
        }

        if (pages > probes && mapped(at + (pages - 1) * page_bytes))
            return false;

        return true;
    }

    /// Slot-aware overload: `slot_absent(page)` returns the bytes from
    /// `page` to the end of its top-level slot when that whole slot is
    /// untranslated (0 otherwise).  Deciding an absent slot costs one call
    /// and does not spend the page budget, so a large span is bounded by the
    /// present pages it actually has to inspect rather than by its length.
    ///
    /// Conservative on purpose: when the page budget runs out inside a
    /// present slot, the rest of the span is walked slot by slot and the
    /// request is REFUSED if any remaining slot is present - a present slot
    /// may hold a translation the probe could not afford to inspect (device
    /// or heap windows are not described by VMAs), so a free span may be
    /// rejected rather than a mapped one accepted.
    template <typename Mapped, typename SlotAbsent>
    bool pages_absent(u64 at, u64 want, u64 page_bytes, Mapped&& mapped, u64 probe_limit,
                      SlotAbsent&& slot_absent) {
        if (want == 0)
            return true;

        if (page_bytes == 0 || at > ~u64{0} - want)
            return false;

        const u64 pages = (want - 1) / page_bytes + 1;

        // The budget counts pages handed to `mapped()`, not address pages:
        // skipping an absent slot advances the cursor without spending it, so
        // the scan still reaches a present slot beyond the cap.
        u64 index  = 0;
        u64 probed = 0;

        while (index < pages && probed < probe_limit) {
            const u64 page = at + index * page_bytes;
            const u64 skip = slot_absent(page);

            if (skip >= page_bytes) {
                const u64 skipped = skip / page_bytes;
                const u64 left    = pages - index;

                index += skipped < left ? skipped : left;

                continue;
            }

            if (mapped(page))
                return false;

            ++probed;
            ++index;
        }

        // The budget stopped early.  Every remaining slot that is present may
        // hold a translation the probe could not afford to inspect (device or
        // heap windows are not described by VMAs), so reject instead of
        // accepting on the strength of the final page alone.
        while (index < pages) {
            const u64 page = at + index * page_bytes;
            const u64 skip = slot_absent(page);

            if (skip < page_bytes)
                return false;

            const u64 skipped = skip / page_bytes;
            const u64 left    = pages - index;

            index += skipped < left ? skipped : left;
        }

        return true;
    }
} // namespace astia::proc
