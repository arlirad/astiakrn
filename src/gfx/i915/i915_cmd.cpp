#include "i915_cmd.hpp"

namespace astia::gfx::i915 {
    namespace {
        constexpr u32 xy_src_copy_cmd  = (2u << 29) | (0x53u << 22) | 6;
        constexpr u32 blt_write_rgba   = (1u << 20) | (2u << 20);
        constexpr u32 blt_depth_32     = 3u << 24;
        constexpr u32 blt_rop_src_copy = 0xCCu << 16;
    } // namespace

    usz emit_xy_src_copy(u32* out, usz capacity, const src_copy& value) {
        if (out == nullptr || capacity < xy_src_copy_dwords || value.width == 0 ||
            value.height == 0)
            return 0;

        if (value.destination_pitch > 0xFFFF || value.source_pitch > 0xFFFF ||
            value.source_x > 0xFFFF || value.source_y > 0xFFFF)
            return 0;

        const u64 destination_x2 =
            static_cast<u64>(value.destination_x) + value.width - 1;
        const u64 destination_y2 =
            static_cast<u64>(value.destination_y) + value.height - 1;

        if (destination_x2 > 0xFFFF || destination_y2 > 0xFFFF)
            return 0;

        out[0] = xy_src_copy_cmd | blt_write_rgba;
        out[1] = blt_depth_32 | blt_rop_src_copy | value.destination_pitch;
        out[2] = (value.destination_y << 16) | value.destination_x;
        out[3] =
            (static_cast<u32>(destination_y2) << 16) | static_cast<u32>(destination_x2);
        out[4] = value.destination_gtt;
        out[5] = value.source_pitch;
        out[6] = (value.source_y << 16) | value.source_x;
        out[7] = value.source_gtt;

        return xy_src_copy_dwords;
    }
} // namespace astia::gfx::i915
