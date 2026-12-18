#pragma once

#include <astia/common.hpp>

namespace astia::mm {
    /// Address range types as reported by the firmware/hypervisor map. The
    /// values match the x86/HVM (PVH) ABI, which in turn matches the ACPI
    /// "System Address Map Interfaces" range types.
    enum class memory_type : u32 {
        usable           = 1,
        reserved         = 2,
        acpi_reclaimable = 3,
        acpi_nvs         = 4,
        unusable         = 5,
        disabled         = 6,
        persistent       = 7,
        /// Firmware-described MMIO window (PCI ECAM, device BARs).  It is not
        /// RAM: the direct map must leave it unmapped so a driver can map it
        /// with device attributes.
        mmio = 8,
    };

    struct memory_region {
        u64         base = 0;
        u64         size = 0;
        memory_type type = memory_type::reserved;
    };

    /// End address of a range. False when `base + size` wraps.
    inline bool range_end(u64 base, u64 size, u64& end) {
        if (base > ~u64{0} - size)
            return false;

        end = base + size;

        return true;
    }

    /// End address of a region. False when `base + size` wraps.
    inline bool region_end(const memory_region& region, u64& end) {
        return range_end(region.base, region.size, end);
    }

    /// True when the region is part of the direct-map contract: every
    /// firmware-described range except explicitly unusable or disabled
    /// address space, and except MMIO windows, which drivers map themselves
    /// with device attributes.  ACPI tables may live in any of the others.
    inline bool direct_map_type(memory_type type) {
        return type != memory_type::unusable && type != memory_type::disabled &&
               type != memory_type::mmio;
    }

    /// A fixed-capacity physical memory map. The PVH option ROM stores at
    /// most 128 e820 entries, which we mirror here.
    class memory_map {
        public:
        static constexpr usz max_regions = 128;

        /// Append a region, reporting whether it was stored. False when the
        /// range is empty, wraps, or the map is full. A region whose end is
        /// below its base is never stored.
        bool try_add(u64 base, u64 size, memory_type type) {
            u64 end = 0;

            if (size == 0 || _count >= max_regions || !range_end(base, size, end))
                return false;

            _regions[_count++] = {base, size, type};

            return true;
        }

        void add(u64 base, u64 size, memory_type type) {
            (void) try_add(base, size, type);
        }

        /// Append a region, absorbing every stored region of the same type
        /// that overlaps or touches it. The union is stored once, so a map
        /// spends a slot only on a genuinely distinct range; a range already
        /// covered by one region leaves that region untouched. False when
        /// the range is empty, wraps, or no slot can be made for it.
        bool try_add_coalesced(u64 base, u64 size, memory_type type) {
            u64 end = 0;

            if (size == 0 || !range_end(base, size, end))
                return false;

            // Keeping a covering region in place avoids a pointless
            // remove-and-append when the map is already at capacity.
            for (const auto& region : *this) {
                u64 region_stop = 0;

                if (region.type == type && region_end(region, region_stop) &&
                    region.base <= base && end <= region_stop)
                    return true;
            }

            // A merge can extend the range into a region already scanned, so
            // restart after every absorbed region instead of tracking indices.
            for (bool merged = true; merged;) {
                merged = false;

                for (usz i = 0; i < _count; ++i) {
                    u64 region_stop = 0;

                    if (_regions[i].type != type || !region_end(_regions[i], region_stop))
                        continue;

                    if (region_stop < base || end < _regions[i].base)
                        continue;

                    if (_regions[i].base < base)
                        base = _regions[i].base;

                    if (region_stop > end)
                        end = region_stop;

                    _regions[i] = _regions[--_count];
                    merged      = true;

                    break;
                }
            }

            return try_add(base, end - base, type);
        }

        /// Drop every stored region, keeping the fixed storage.
        void clear() {
            _count = 0;
        }

        /// Clip every region to [0, limit): regions at or above the limit are
        /// dropped and a region spanning it is shortened.  A 32-bit kernel
        /// uses this to keep memory it cannot address out of the frame pool
        /// and the direct map.
        void clip(u64 limit) {
            usz kept = 0;

            for (usz i = 0; i < _count; ++i) {
                memory_region region = _regions[i];

                if (region.base >= limit)
                    continue;

                if (region.size > limit - region.base)
                    region.size = limit - region.base;

                _regions[kept++] = region;
            }

            _count = kept;
        }

        usz count() const {
            return _count;
        }

        const memory_region* begin() const {
            return _regions;
        }

        const memory_region* end() const {
            return _regions + _count;
        }

        const memory_region& operator[](usz index) const {
            return _regions[index];
        }

        private:
        memory_region _regions[max_regions]{};
        usz           _count = 0;
    };

    /// Highest end address of a usable region. False when a stored usable
    /// region wraps past the end of the address space. `add()` rejects such
    /// ranges, so the false branch is an invariant check rather than a path
    /// reachable through the public API.
    inline bool usable_top(const memory_map& map, u64& top) {
        top = 0;

        for (const auto& region : map) {
            if (region.type != memory_type::usable)
                continue;

            u64 end = 0;

            if (!region_end(region, end))
                return false;

            if (end > top)
                top = end;
        }

        return true;
    }

    /// Highest end address of a directly mappable region. False when a stored
    /// such region wraps past the end of the address space; `add()` rejects
    /// those, so the branch guards the invariant for consumers.
    inline bool direct_map_top(const memory_map& map, u64& top) {
        top = 0;

        for (const auto& region : map) {
            if (!direct_map_type(region.type))
                continue;

            u64 end = 0;

            if (!region_end(region, end))
                return false;

            if (end > top)
                top = end;
        }

        return true;
    }

    /// Append to `out` every part of `map`'s usable regions that lies outside
    /// each `reserved` region. Both inputs are passed through at byte
    /// granularity: usable spans are not rounded outward and reservations are
    /// not rounded inward, so the result describes exactly the bytes the map
    /// says are usable.
    ///
    /// The allocator owns the frame-granularity decision; ingestion owns
    /// nothing. A frame is freed only after the allocator rounds a span
    /// inward to the whole frames inside it, never because a boot-time
    /// helper widened a partially described range.
    ///
    /// The result is the usable set a boot loader hands to the frame
    /// allocator: firmware-reserved, kernel image, initrd, DTB and framebuffer
    /// ranges must not be in it. Returns false when the split result does not
    /// fit in `out`'s fixed capacity; callers must then treat the boot
    /// contract as unsatisfiable rather than silently dropping a span.
    /// `out` must not alias `map` or `reserved`.
    inline bool usable_without_reserved(const memory_map& map, const memory_map& reserved,
                                        memory_map& out) {
        struct cut {
            u64 base = 0;
            u64 end  = 0;
        };

        cut cuts[memory_map::max_regions];

        usz cut_count = 0;

        for (const auto& region : reserved) {
            u64 end = 0;

            if (!region_end(region, end))
                continue;

            if (cut_count >= memory_map::max_regions)
                return false;

            cuts[cut_count++] = {region.base, end};
        }

        for (const auto& region : map) {
            if (region.type != memory_type::usable)
                continue;

            u64 stop = 0;

            if (!region_end(region, stop))
                continue;

            u64 cursor = region.base;

            while (cursor < stop) {
                u64 jump_end = cursor;
                u64 next_cut = stop;

                for (usz index = 0; index < cut_count; ++index) {
                    const cut& reservation = cuts[index];

                    if (reservation.end <= cursor || reservation.base >= stop)
                        continue;

                    if (reservation.base <= cursor) {
                        if (reservation.end > jump_end)
                            jump_end = reservation.end;
                    }
                    else if (reservation.base < next_cut) {
                        next_cut = reservation.base;
                    }
                }

                if (jump_end > cursor) {
                    cursor = jump_end;

                    continue;
                }

                if (next_cut > cursor &&
                    !out.try_add(cursor, next_cut - cursor, memory_type::usable))
                    return false;

                cursor = next_cut;
            }
        }

        return true;
    }
} // namespace astia::mm
