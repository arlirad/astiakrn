#include "framebuffer_console.hpp"

#include <astia/arch/framebuffer.hpp>

extern "C" {
extern const unsigned char _binary_aex2_font_psf_start[];
extern const unsigned char _binary_aex2_font_psf_end[];
}

namespace astia::dev {
    namespace {
        framebuffer_console backend;

        void pan_framebuffer(void*, usz offset) {
            (void) arch::set_framebuffer_scanout(offset);
        }
    } // namespace

    bool framebuffer_console::initialize(const boot::framebuffer_info& info) {
        if (!info.valid() || static_cast<u64>(info.pitch) * info.height > ~usz{0})
            return false;

        const usz font_length =
            static_cast<usz>(_binary_aex2_font_psf_end - _binary_aex2_font_psf_start);

        if (!_font.load(span<const u8>(_binary_aex2_font_psf_start, font_length)))
            return false;

        const usz bytes     = static_cast<usz>(info.pitch) * info.height;
        const u32 glyph     = _font.glyph_height();
        const u32 text_rows = glyph == 0 ? 0 : info.height / glyph;
        const usz row_bytes = static_cast<usz>(info.pitch) * glyph;

        u32 ring_rows = text_rows > 64 ? 128 : text_rows * 2;

        if (ring_rows > 128)
            ring_rows = 128;

        // A ring needs at least one row of slack for the partial bottom row.
        if (ring_rows <= text_rows)
            ring_rows = 0;

        if (arch::map_framebuffer_writeback(info.physical_address, bytes, ring_rows,
                                            row_bytes, info.pitch, _writeback)) {
            if (!_renderer.attach(info, _writeback.pixels, _font, _writeback.ring_rows))
                return false;

            _renderer.set_pan(&pan_framebuffer, nullptr);

            return true;
        }

        auto mapping = mmio_mapping::map_framebuffer(info.physical_address, bytes);
        if (!mapping)
            return false;

        if (!_renderer.attach(info, mapping.value.base(), _font))
            return false;

        _renderer.set_pan(nullptr, nullptr);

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
