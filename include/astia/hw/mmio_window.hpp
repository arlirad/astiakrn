#pragma once

#include <astia/common.hpp>
#include <astia/optional.hpp>
#include <astia/resource_limits.hpp>

namespace astia::hw {
    /// Virtual-range allocator for the generic MMIO window.
    ///
    /// The window is one contiguous virtual extent; a mapping reclaims its
    /// whole page-rounded length on release, so repeated map/release cycles
    /// reuse the same addresses instead of walking a monotonically increasing
    /// cursor into exhaustion. Live extents are kept in ascending base order,
    /// which makes the lowest fitting hole the first-fit candidate.
    ///
    /// The allocator is a pure range bookkeeping policy: it owns no lock, no
    /// page table and no arch reservation, and callers pass page-aligned
    /// lengths. Its capacity equals the arch ownership table's, so a live
    /// extent always has a matching reservation.
    class mmio_window_allocator {
        public:
        static constexpr usz capacity = resource_limits::policy::pci_resources;

        struct extent {
            u64 base  = 0;
            u64 bytes = 0;
        };

        /// Replace the window and drop every tracked extent. `limit` is
        /// exclusive; an empty window refuses every allocation.
        void configure(u64 base, u64 limit) {
            _count = 0;
            _base  = base;
            _limit = limit;
        }

        bool configured() const {
            return _limit != 0;
        }

        u64 base() const {
            return _base;
        }

        u64 limit() const {
            return _limit;
        }

        /// Lowest free range of `bytes`, or `error_t::enomem` when no hole and
        /// no tail space fits (this includes a full extent table).
        optional<u64> allocate(u64 bytes) {
            if (bytes == 0)
                return error_t::einval;

            usz index  = 0;
            u64 cursor = _base;

            while (index < _count) {
                const extent& item = _extents[index];

                if (item.base > cursor && item.base - cursor >= bytes)
                    break;

                if (item.base + item.bytes > cursor)
                    cursor = item.base + item.bytes;

                ++index;
            }

            if (cursor > _limit || bytes > _limit - cursor || _count == capacity)
                return error_t::enomem;

            insert(index, {cursor, bytes});

            return cursor;
        }

        /// Return exactly the extent `base`/`bytes` to the window. A range that
        /// is not the live extent at `base` (unknown base, different length, or
        /// a live extent owned by another mapping) is refused without changing
        /// any bookkeeping, so a stale or duplicate release cannot free a range
        /// that is still referenced.
        bool release(u64 base, u64 bytes) {
            const usz index = lower_bound(base);

            if (index == _count || _extents[index].base != base ||
                _extents[index].bytes != bytes)
                return false;

            erase(index);

            return true;
        }

        /// True when `base`/`bytes` is exactly one live extent.
        bool holds(u64 base, u64 bytes) const {
            const usz index = lower_bound(base);

            return index != _count && _extents[index].base == base &&
                   _extents[index].bytes == bytes;
        }

        usz live_extents() const {
            return _count;
        }

        u64 allocated_bytes() const {
            u64 total = 0;

            for (usz i = 0; i < _count; ++i) {
                total += _extents[i].bytes;
            }

            return total;
        }

        const extent* extents() const {
            return _extents;
        }

        private:
        /// First index whose base is at or above `base`.
        usz lower_bound(u64 base) const {
            usz index = 0;

            while (index < _count && _extents[index].base < base) {
                ++index;
            }

            return index;
        }

        void insert(usz index, extent value) {
            for (usz i = _count; i > index; --i) {
                _extents[i] = _extents[i - 1];
            }

            _extents[index] = value;

            ++_count;
        }

        void erase(usz index) {
            for (usz i = index; i + 1 < _count; ++i) {
                _extents[i] = _extents[i + 1];
            }

            --_count;
        }

        extent _extents[capacity]{};
        usz    _count = 0;
        u64    _base  = 0;
        u64    _limit = 0;
    };
} // namespace astia::hw
