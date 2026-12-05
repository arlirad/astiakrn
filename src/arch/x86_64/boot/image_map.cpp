#include "image_map.hpp"

#include <astia/arch/layout.hpp>

namespace astia::arch::x86_64 {
    namespace {
        constexpr u64 mapping_page_size = 1ull << 12;

        bool page_aligned(u64 value) {
            return (value & (mapping_page_size - 1)) == 0;
        }
    } // namespace

    bool map_kernel_image_segments(page_map& map, u64 virtual_base,
                                   const kernel_image_segment* segments, usz count) {
        if (segments == nullptr && count != 0)
            return false;

        if (!page_aligned(virtual_base))
            return false;

        for (usz index = 0; index < count; ++index) {
            const kernel_image_segment& segment = segments[index];

            if (!page_aligned(segment.physical) || !page_aligned(segment.size))
                return false;

            for (u64 offset = 0; offset < segment.size; offset += mapping_page_size) {
                if (!map.map_4k(virtual_base + segment.physical + offset,
                                segment.physical + offset, segment.flags))
                    return false;
            }
        }

        return true;
    }

    bool protect_kernel_image_direct_map(page_map& map, u64 virtual_base,
                                         const kernel_image_segment* segments,
                                         usz                         count) {
        return map_kernel_image_segments(map, virtual_base, segments, count);
    }
} // namespace astia::arch::x86_64
