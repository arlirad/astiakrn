#include "../../arch/armv7/cache.hpp"
#include "amdgpu/internal.hpp"
#include "i915/internal.hpp"
#include "internal.hpp"

// No ARMv7 GPU driver yet: the bring-up console is the PL011 or the
// platform's linear framebuffer.  The generic gfx layer probes both paths and
// falls back to a text console.
namespace astia::gfx::detail {
    void clean_display_cache(void* address, usz bytes) {
        astia::arch::armv7::cache::clean_data(reinterpret_cast<astia::u64>(address),
                                              bytes);
    }

    device* probe_amdgpu(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_i915(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_boot(const boot::framebuffer_info& info) {
        return probe_boot_linear(info);
    }
} // namespace astia::gfx::detail
