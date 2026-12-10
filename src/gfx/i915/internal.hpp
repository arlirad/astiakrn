#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// Intel display probe.  Returns a process-lifetime device or nullptr;
    /// bringup() decides whether it becomes the primary device.
    device* probe_i915(const boot::framebuffer_info& info);
} // namespace astia::gfx::detail
