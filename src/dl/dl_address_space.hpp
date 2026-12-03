#pragma once

#include <astia/common.hpp>

namespace astia::dl::detail {
    /// A half-open byte range.  `span == 0` marks an invalid reservation.
    struct address_extent {
        u64 base = 0;
        u64 span = 0;

        constexpr u64 end() const {
            return base + span;
        }

        constexpr bool valid() const {
            return span != 0;
        }
    };

    using address_reservation = address_extent;

    /// Address-ordered first-fit allocator for the global dynamic-image gap.
    ///
    /// Live reservations and free holes are tracked separately and are always
    /// disjoint: a reservation is carved out of one hole or out of the
    /// not-yet-issued high-water region, so it can never overlap a live image.
    /// Releasing a reservation inserts it into the address-ordered hole list,
    /// merges it with both neighbours, and rewinds the high-water mark when
    /// the merged hole reaches the top.  A fully drained allocator therefore
    /// returns to its low bound instead of leaving a permanent bump.
    ///
    /// Allocation falls back to the high-water mark when no hole is large
    /// enough and fails (returns an invalid reservation) when neither fits.
    /// All extents are rounded to the configured power-of-two alignment, so a
    /// base is always congruence-correct for any PT_LOAD `p_align` up to it.
    template <u32 MaxLive>
    class address_range_allocator {
        public:
        static constexpr u32 max_holes = MaxLive + 1;

        constexpr address_range_allocator(u64 low, u64 high, u64 alignment)
            : _low(low), _high(high), _alignment(alignment), _high_water(low) {}

        constexpr u64 low() const {
            return _low;
        }

        constexpr u64 high() const {
            return _high;
        }

        constexpr u64 alignment() const {
            return _alignment;
        }

        constexpr u64 high_water() const {
            return _high_water;
        }

        constexpr u32 live_count() const {
            return _live_count;
        }

        constexpr u32 hole_count() const {
            return _hole_count;
        }

        constexpr address_extent live(u32 index) const {
            return index < _live_count ? _live[index] : address_extent{};
        }

        constexpr address_extent hole(u32 index) const {
            return index < _hole_count ? _holes[index] : address_extent{};
        }

        /// Reserve `bytes`, rounded up to the alignment.  Holes are searched
        /// from the lowest address so a freed non-LIFO span is reused before
        /// the high-water mark advances.
        address_reservation reserve(u64 bytes) {
            const u64 span = rounded(bytes);

            if (span == 0 || _live_count == MaxLive)
                return {};

            u64 base = 0;

            if (!take_from_hole(span, base)) {
                if (_high_water > _high || span > _high - _high_water)
                    return {};

                base        = _high_water;
                _high_water = base + span;
            }

            _live[_live_count++] = address_extent{base, span};

            return address_extent{base, span};
        }

        /// Return a reservation to the hole list.  Returns false when the
        /// extent was not live, so a double release cannot corrupt the map.
        bool release(address_reservation value) {
            if (!value.valid())
                return false;

            u32 index = _live_count;

            for (u32 i = 0; i < _live_count; ++i) {
                if (_live[i].base == value.base && _live[i].span == value.span) {
                    index = i;

                    break;
                }
            }

            if (index == _live_count)
                return false;

            _live[index]       = _live[--_live_count];
            _live[_live_count] = {};

            if (!insert_hole(value))
                return false;

            coalesce();
            rewind();

            return true;
        }

        /// Structural invariant used by tests and by the allocator's own
        /// reasoning: every live extent and hole stays inside the configured
        /// range, is aligned, and no two of them overlap.
        constexpr bool invariant_holds() const {
            if (_alignment == 0 || (_alignment & (_alignment - 1)) != 0 || _low > _high ||
                _high_water < _low || _high_water > _high || _live_count > MaxLive ||
                _hole_count > max_holes)
                return false;

            for (u32 i = 0; i < _live_count; ++i) {
                if (!extent_in_range(_live[i]) || overlaps_any(_live[i], _live, i) ||
                    overlaps_any(_live[i], _holes, _hole_count))
                    return false;
            }

            for (u32 i = 0; i < _hole_count; ++i) {
                if (!extent_in_range(_holes[i]) || _holes[i].end() > _high_water ||
                    overlaps_any(_holes[i], _holes, i))
                    return false;

                if (i + 1 < _hole_count && _holes[i].end() >= _holes[i + 1].base)
                    return false;
            }

            if (_live_count == 0)
                return _high_water == _low && _hole_count == 0;

            u64 highest = 0;

            for (u32 i = 0; i < _live_count; ++i) {
                if (_live[i].end() > highest)
                    highest = _live[i].end();
            }

            return highest == _high_water;
        }

        private:
        constexpr bool extent_in_range(address_extent value) const {
            return value.valid() && value.base >= _low && value.end() <= _high &&
                   (value.base % _alignment) == 0 && (value.span % _alignment) == 0;
        }

        template <u32 Capacity>
        constexpr bool overlaps_any(address_extent value,
                                    const address_extent (&list)[Capacity],
                                    u32 count) const {
            for (u32 i = 0; i < count; ++i) {
                if (value.base < list[i].end() && list[i].base < value.end())
                    return true;
            }

            return false;
        }

        /// Round up to the alignment, rejecting zero, overflow, and spans
        /// larger than the whole configured range.
        constexpr u64 rounded(u64 bytes) const {
            if (bytes == 0 || _alignment == 0 || _high < _low || bytes > _high - _low ||
                bytes > ~u64{0} - (_alignment - 1))
                return 0;

            return (bytes + _alignment - 1) & ~(_alignment - 1);
        }

        bool take_from_hole(u64 span, u64& base) {
            for (u32 i = 0; i < _hole_count; ++i) {
                auto& value = _holes[i];

                if (value.span < span)
                    continue;

                base = value.base;

                if (value.span == span) {
                    remove_hole(i);
                }
                else {
                    value.base += span;
                    value.span -= span;
                }

                return true;
            }

            return false;
        }

        bool insert_hole(address_extent value) {
            if (_hole_count == max_holes)
                return false;

            u32 index = 0;

            while (index < _hole_count && _holes[index].base < value.base) {
                ++index;
            }

            for (u32 i = _hole_count; i > index; --i) {
                _holes[i] = _holes[i - 1];
            }

            _holes[index] = value;

            ++_hole_count;

            return true;
        }

        void remove_hole(u32 index) {
            for (u32 i = index; i + 1 < _hole_count; ++i) {
                _holes[i] = _holes[i + 1];
            }

            _holes[--_hole_count] = {};
        }

        void coalesce() {
            u32 i = 0;

            while (i + 1 < _hole_count) {
                if (_holes[i].end() != _holes[i + 1].base) {
                    ++i;

                    continue;
                }

                _holes[i].span += _holes[i + 1].span;

                remove_hole(i + 1);
            }
        }

        void rewind() {
            while (_hole_count != 0 && _holes[_hole_count - 1].end() == _high_water) {
                _high_water = _holes[_hole_count - 1].base;

                remove_hole(_hole_count - 1);
            }
        }

        u64            _low        = 0;
        u64            _high       = 0;
        u64            _alignment  = 0;
        u64            _high_water = 0;
        address_extent _holes[max_holes]{};
        u32            _hole_count = 0;
        address_extent _live[MaxLive]{};
        u32            _live_count = 0;
    };
} // namespace astia::dl::detail
