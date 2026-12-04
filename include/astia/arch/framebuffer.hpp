#pragma once

#include <astia/common.hpp>
#include <astia/hw/mmio.hpp>

namespace astia::arch {
    /// A write-back framebuffer buffer that the display scans through the
    /// graphics aperture's GTT entries. The mapping is the WC alias the
    /// renderer writes through; the physical range the GTT points at.
    struct framebuffer_writeback {
        volatile void*   pixels   = nullptr;
        u64              physical = 0;
        usz              size     = 0;
        hw::mmio_mapping mapping{};

        /// Non-zero when the buffer is a ring the display can pan through.
        u32 ring_rows = 0;
        /// Bytes of one text row (pitch * glyph height).
        usz row_bytes = 0;

        /// Live plane surface register and the mapping that owns it.
        volatile u32*    scanout_register = nullptr;
        hw::mmio_mapping scanout_mapping{};
    };

    /// Allocate a contiguous system-RAM buffer, point the GTT entries that
    /// back `aperture` at it, and return its direct-map address. The display
    /// keeps scanning the same aperture; only the backing memory changes from
    /// uncached stolen memory to write-back RAM. False leaves the aperture
    /// mapping untouched.
    ///
    /// With `ring_rows` non-zero the buffer becomes a circular ring of that
    /// many text rows: GTT entries wrap at the ring end and the display can
    /// pan by `scroll_base * row_bytes` without copying pixels. Falls back to
    /// a linear visible-size buffer when the plane register or ring geometry
    /// is unavailable; `out.ring_rows` says which mode was chosen.
    bool map_framebuffer_writeback(u64 aperture, usz visible_size, u32 ring_rows,
                                   usz row_bytes, usz pitch, framebuffer_writeback& out);

    /// True when the boot VGA function is an Intel display device.
    bool framebuffer_is_intel();

    /// True when the active primary plane's surface register was located.
    bool framebuffer_scanout_available();

    /// Move the display's scanout start inside the mapped aperture. Offset is
    /// in bytes from the aperture base; the plane latches it on the next
    /// vblank.
    bool set_framebuffer_scanout(usz offset);
} // namespace astia::arch
