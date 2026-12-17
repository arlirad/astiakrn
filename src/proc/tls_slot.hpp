#pragma once

#include <astia/common.hpp>

#include "mmap_region.hpp"

namespace astia::proc {
    /// Geometry of the per-thread TLS slot table.  A thread's slot allocates
    /// downwards from `first`, one `stride` apart; `slots` is the size of the
    /// table and the process's thread limit.
    struct tls_slot_layout {
        u64 first  = 0;
        u64 stride = 0;
        u32 slots  = 0;
    };

    /// Whether [base, base + bytes) is clear of every VMA in `regions`.
    /// `regions` is the process's VMA list; only the ranges matter here.
    inline bool tls_slot_range_free(const mmap_region* regions, u64 base, u64 bytes) {
        for (const mmap_region* it = regions; it != nullptr; it = it->next) {
            if (base < it->end() && it->base < base + bytes)
                return false;
        }

        return true;
    }

    /// Pick the slot for thread `id`: start `id % slots` strides below
    /// `first` and step one stride further down while `range_free` rejects
    /// the candidate.  Returns false when every candidate within the table
    /// is occupied.
    ///
    /// The walk is bounded by `slots` steps.  The initial candidate is at
    /// most `slots - 1` strides below `first` and the loop probes at most
    /// `slots` candidates, so the lowest base it can ever probe is
    /// `first - (2 * slots - 2) * stride`.  Callers budget one stride more,
    /// `first - (2 * slots - 1) * stride`, to prove the arena stays above
    /// the device MMIO window.
    template <typename RangeFree>
    bool place_tls_slot(const tls_slot_layout& layout, u32 id, u64 bytes,
                        RangeFree&& range_free, u64& base) {
        if (layout.slots == 0 || layout.stride == 0)
            return false;

        const u64 offset = static_cast<u64>(id % layout.slots) * layout.stride;

        // A zero base is the "no room" sentinel every caller checks, so it
        // must never be handed out - not even when the first candidate lands
        // exactly on it.
        if (offset >= layout.first)
            return false;

        base = layout.first - offset;

        for (u32 attempt = 0; attempt < layout.slots; ++attempt) {
            if (range_free(base, bytes))
                return true;

            // The next candidate would be zero (the no-room sentinel) -
            // stop after probing `stride` instead of stepping onto it.
            if (base <= layout.stride)
                return false;

            base -= layout.stride;
        }

        return false;
    }
} // namespace astia::proc
