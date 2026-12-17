#include "amdgpu/internal.hpp"
#include "i915/internal.hpp"
#include "internal.hpp"

// No ppc64 display driver yet: the console is the PAPR virtual terminal.
// generic gfx layer probes both paths and falls back to a text console.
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
