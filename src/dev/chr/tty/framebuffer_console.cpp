#include "framebuffer_console.hpp"

#include <astia/gfx/device.hpp>

extern "C" {
extern const unsigned char _binary_aex2_font_psf_start[];
extern const unsigned char _binary_aex2_font_psf_end[];
}

namespace astia::dev {
    namespace {
        framebuffer_console backend;

        void pan_framebuffer(void* context, usz offset) {
            static_cast<framebuffer_console*>(context)->pan(offset);
        }
    } // namespace

    bool framebuffer_console::initialize(const boot::framebuffer_info& info) {
        if (!info.valid() || static_cast<u64>(info.pitch) * info.height > ~usz{0})
            return false;

        const usz font_length =
            static_cast<usz>(_binary_aex2_font_psf_end - _binary_aex2_font_psf_start);

        if (!_font.load(span<const u8>(_binary_aex2_font_psf_start, font_length)))
            return false;

        if (!gfx::bringup(info))
            return false;

        const u32 glyph     = _font.glyph_height();
        const u32 text_rows = glyph == 0 ? 0 : info.height / glyph;
        const usz row_bytes = static_cast<usz>(info.pitch) * glyph;

        u32 ring_rows = text_rows > 64 ? 128 : text_rows * 2;

        if (ring_rows <= text_rows)
            ring_rows = 0;

        gfx::surface_desc desc{};

        desc.width     = info.width;
        desc.height    = ring_rows != 0 ? ring_rows * glyph : info.height;
        desc.pitch     = info.pitch;
        desc.ring_rows = ring_rows;
        desc.row_bytes = row_bytes;
        desc.format    = info.pixel_format;

        gfx::device*           device = gfx::primary();
        optional<gfx::surface> surface{error_t::enosys};

        if (device != nullptr)
            surface = device->alloc_surface(desc);

        if (!surface && gfx::fallback() != nullptr && gfx::fallback() != device) {
            device  = gfx::fallback();
            surface = device->alloc_surface(desc);
        }

        if (!surface)
            return false;

        _device  = device;
        _surface = static_cast<gfx::surface&&>(surface.value);

        if (!_renderer.attach(info, _surface.pixels(), _font, _surface.info().ring_rows))
            return false;

        _renderer.set_pan(&pan_framebuffer, this);

        return true;
    }

    void framebuffer_console::pan(usz offset) {
        if (_device == nullptr)
            return;

        const u32 pitch = _surface.info().pitch;

        if (pitch == 0 || offset % pitch != 0)
            return;

        (void) _device->pan(_surface.handle(), static_cast<u32>(offset / pitch));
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
