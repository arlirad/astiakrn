#pragma once

#include <astia/common.hpp>

#include "mmap_region.hpp"

namespace astia::proc {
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
        if (hint != 0 && (hint % page_bytes) == 0 && hint >= floor &&
            hint + want >= hint && hint + want <= ceiling && !overlaps(hint) &&
            available(hint))
            return hint;

        // Each candidate is the top slice of one hole - [previous end, this
        // base) - and the last hole runs to the ceiling.  Keeping the highest
        // slice that fits preserves first-fit-from-the-top and can never hand
        // out an address a live mapping already occupies.
        u64 best  = 0;
        u64 lower = floor;

        for (mmap_region* it = list; it != nullptr; it = it->next) {
            const u64 upper = it->base < ceiling ? it->base : ceiling;

            if (upper >= lower && upper - lower >= want && available(upper - want))
                best = upper - want;

            lower = it->end();
        }

        if (ceiling >= lower && ceiling - lower >= want && available(ceiling - want))
            best = ceiling - want;

        return best;
    }
} // namespace astia::proc
