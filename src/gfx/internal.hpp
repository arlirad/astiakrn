#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// Generic probe of the firmware-provided linear framebuffer.  Returns a
    /// process-lifetime device or nullptr.
    device* probe_boot(const boot::framebuffer_info& info);

    /// Linear-framebuffer device behind probe_boot() on ports whose display
    /// controller hands the kernel a plain scanout buffer.
    device* probe_boot_linear(const boot::framebuffer_info& info);
} // namespace astia::gfx::detail
