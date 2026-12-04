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
    };

    /// Allocate a contiguous system-RAM buffer, point the GTT entries that
    /// back `aperture` at it, and return its direct-map address. The display
    /// keeps scanning the same aperture; only the backing memory changes from
    /// uncached stolen memory to write-back RAM. False leaves the aperture
    /// mapping untouched.
    bool map_framebuffer_writeback(u64 aperture, usz size, framebuffer_writeback& out);
} // namespace astia::arch
