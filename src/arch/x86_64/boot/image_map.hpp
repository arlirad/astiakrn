#pragma once

#include <astia/arch/page_map.hpp>
#include <astia/common.hpp>

namespace astia::arch::x86_64 {
    struct kernel_image_segment {
        u64        physical = 0;
        u64        size     = 0;
        page_flags flags    = page_flags::none;
    };

    inline constexpr page_flags kernel_image_text_flags = page_flags::present;

    inline constexpr page_flags kernel_image_rodata_flags =
        page_flags::present | page_flags::no_execute;

    inline constexpr page_flags kernel_image_data_flags =
        page_flags::present | page_flags::writable | page_flags::no_execute;

    inline constexpr page_flags kernel_image_table_flags = kernel_image_data_flags;

    bool map_kernel_image_segments(page_map& map, u64 virtual_base,
                                   const kernel_image_segment* segments, usz count);

    bool protect_kernel_image_direct_map(page_map& map, u64 virtual_base,
                                         const kernel_image_segment* segments, usz count);
} // namespace astia::arch::x86_64
