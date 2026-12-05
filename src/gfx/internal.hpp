#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// Early display probe paths.  Both return a process-lifetime device or
    /// nullptr; bringup() decides which one is primary.
    device* probe_i915(const boot::framebuffer_info& info);
    device* probe_boot(const boot::framebuffer_info& info);
} // namespace astia::gfx::detail
