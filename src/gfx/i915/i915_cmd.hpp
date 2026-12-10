#pragma once

#include <astia/common.hpp>

namespace astia::gfx::i915 {
    /// Gen9 XY_SRC_COPY_BLT encoding.
    ///
    /// Both addresses are GGTT (aperture) addresses.  The rectangles are in
    /// pixels and the pitches are bytes.  The command copies the source
    /// rectangle to the destination rectangle using a 32-bit source copy ROP.
    struct src_copy {
        u32 destination_gtt   = 0;
        u32 source_gtt        = 0;
        u32 destination_pitch = 0;
        u32 source_pitch      = 0;
        u32 destination_x     = 0;
        u32 destination_y     = 0;
        u32 source_x          = 0;
        u32 source_y          = 0;
        u32 width             = 0;
        u32 height            = 0;
    };

    constexpr usz xy_src_copy_dwords = 8;

    /// Encode one XY_SRC_COPY_BLT into `out`.  Returns the number of dwords
    /// written, or 0 when the capacity or the rectangle is invalid.
    usz emit_xy_src_copy(u32* out, usz capacity, const src_copy& value);
} // namespace astia::gfx::i915
