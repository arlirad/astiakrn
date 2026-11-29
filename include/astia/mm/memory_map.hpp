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
    /// address space. ACPI tables may live in any of these ranges.
    inline bool direct_map_type(memory_type type) {
        return type != memory_type::unusable && type != memory_type::disabled;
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

    /// A half-open physical span snapped to frame boundaries.
    struct frame_span {
        u64 base = 0;
        u64 end  = 0;
    };

    namespace detail {
        /// Snap `base`/`size` to whole frames. False for empty, wrapping or
        /// overflow-prone ranges.
        inline bool frame_span_from(u64 base, u64 size, frame_span& span) {
            if (size == 0 || base > ~u64{0} - size)
                return false;

            const u64 end = base + size;

            if (end > ~u64{0} - (page_size - 1))
                return false;

            span.base = base & ~page_mask;
            span.end  = (end + page_mask) & ~page_mask;

            return span.base < span.end;
        }
    } // namespace detail

    /// Append to `out` every part of `map`'s usable regions that lies outside
    /// each `reserved` region. Reservations are widened to whole frames and
    /// usable spans are clipped to frame boundaries, so a frame is reported
    /// usable only when no reservation touches it.
    ///
    /// The result is the usable set a boot loader hands to the frame
    /// allocator: firmware-reserved, kernel image, initrd, DTB and framebuffer
    /// ranges must not be in it. Returns false when the split result does not
    /// fit in `out`'s fixed capacity; callers must then treat the boot
    /// contract as unsatisfiable rather than silently dropping a span.
    /// `out` must not alias `map` or `reserved`.
    inline bool usable_without_reserved(const memory_map& map, const memory_map& reserved,
                                        memory_map& out) {
        frame_span cuts[memory_map::max_regions];

        usz cut_count = 0;

        for (const auto& region : reserved) {
            frame_span span;

            if (!detail::frame_span_from(region.base, region.size, span))
                continue;

            if (cut_count >= memory_map::max_regions)
                return false;

            cuts[cut_count++] = span;
        }

        for (const auto& region : map) {
            if (region.type != memory_type::usable)
                continue;

            frame_span span;

            if (!detail::frame_span_from(region.base, region.size, span))
                continue;

            u64 cursor = span.base;

            while (cursor < span.end) {
                u64 jump_end = cursor;
                u64 next_cut = span.end;

                for (usz index = 0; index < cut_count; ++index) {
                    const frame_span& cut = cuts[index];

                    if (cut.end <= cursor || cut.base >= span.end)
                        continue;

                    if (cut.base <= cursor) {
                        if (cut.end > jump_end)
                            jump_end = cut.end;
                    }
                    else if (cut.base < next_cut) {
                        next_cut = cut.base;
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
