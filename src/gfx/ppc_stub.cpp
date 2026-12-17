#include "amdgpu/internal.hpp"
#include "i915/internal.hpp"
#include "internal.hpp"

// No ppc32 display driver yet: the bring-up console is the NS16550 UART.
// The generic gfx layer probes every path and falls back to a text console.
namespace astia::gfx::detail {
    device* probe_amdgpu(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_i915(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_boot(const boot::framebuffer_info&) {
        return nullptr;
    }
} // namespace astia::gfx::detail
