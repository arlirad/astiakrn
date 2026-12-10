#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// Generic probe of the firmware-provided linear framebuffer.  Returns a
    /// process-lifetime device or nullptr.
    device* probe_boot(const boot::framebuffer_info& info);
} // namespace astia::gfx::detail
