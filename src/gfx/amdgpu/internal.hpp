#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// AMD display probe.  Returns a process-lifetime device or nullptr.
    device* probe_amdgpu(const boot::framebuffer_info& info);
} // namespace astia::gfx::detail
