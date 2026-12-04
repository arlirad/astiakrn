#include "framebuffer_console.hpp"

#include <astia/arch/framebuffer.hpp>

extern "C" {
extern const unsigned char _binary_aex2_font_psf_start[];
extern const unsigned char _binary_aex2_font_psf_end[];
}

namespace astia::dev {
    namespace {
        framebuffer_console backend;
    }

    bool framebuffer_console::initialize(const boot::framebuffer_info& info) {
        if (!info.valid() || static_cast<u64>(info.pitch) * info.height > ~usz{0})
            return false;

        const usz font_length =
            static_cast<usz>(_binary_aex2_font_psf_end - _binary_aex2_font_psf_start);

        if (!_font.load(span<const u8>(_binary_aex2_font_psf_start, font_length)))
            return false;

        const usz bytes = static_cast<usz>(info.pitch) * info.height;

        arch::framebuffer_writeback writeback{};

        if (arch::map_framebuffer_writeback(info.physical_address, bytes, writeback)) {
            if (!_renderer.attach(info, writeback.pixels, _font))
                return false;

            _mapping = static_cast<hw::mmio_mapping&&>(writeback.mapping);

            return true;
        }

        auto mapping = mmio_mapping::map_framebuffer(
            info.physical_address, static_cast<usz>(info.pitch) * info.height);
        if (!mapping)
            return false;

        if (!_renderer.attach(info, mapping.value.base(), _font))
            return false;

        _mapping = static_cast<mmio_mapping&&>(mapping.value);

        return true;
    }

    bool framebuffer_console_activate() {
        return !framebuffer_console_enabled() ||
               (backend.available() && select_console_backend(&backend));
    }

    framebuffer_console* framebuffer_console_backend() {
        return backend.available() ? &backend : nullptr;
    }

    bool framebuffer_console_init(const boot::boot_info* info) {
        if (info == nullptr || !info->framebuffer.valid())
            return true;

        return backend.initialize(info->framebuffer);
    }
} // namespace astia::dev
