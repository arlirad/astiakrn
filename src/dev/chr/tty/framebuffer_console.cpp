#include "framebuffer_console.hpp"

#include <astia/gfx/device.hpp>

#include "virtual_terminal.hpp"

extern "C" {
extern const unsigned char _binary_aex2_font_psf_start[];
extern const unsigned char _binary_aex2_font_psf_end[];
}

namespace astia::dev {
    namespace {
        framebuffer_console& display() {
            static framebuffer_console value;

            return value;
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

        _info = info;

        if (!create_scanout())
            return false;

        _ready = true;

        gfx::set_console_owner(this);

        return true;
    }

    bool framebuffer_console::create_scanout() {
        const u32 glyph     = _font.glyph_height();
        const u32 text_rows = glyph == 0 ? 0 : _info.height / glyph;

        u32 ring_rows = text_rows > 64 ? 128 : text_rows * 2;

        if (ring_rows <= text_rows)
            ring_rows = 0;

        gfx::scanout_desc desc{};

        desc.width          = _info.width;
        desc.visible_height = _info.height;
        desc.pitch          = _info.pitch;
        desc.ring_rows      = ring_rows;
        desc.row_height     = glyph;
        desc.format         = _info.pixel_format;

        gfx::device*           device = gfx::primary();
        optional<gfx::scanout> scanout{error_t::enosys};

        if (device != nullptr)
            scanout = device->create_scanout(desc);

        if (!scanout && gfx::fallback() != nullptr && gfx::fallback() != device) {
            device  = gfx::fallback();
            scanout = device->create_scanout(desc);
        }

        if (!scanout)
            return false;

        _scanout        = static_cast<gfx::scanout&&>(scanout.value);
        _visible_height = _info.height;

        return true;
    }

    bool framebuffer_console::suspend_graphics() {
        if (!_ready)
            return true;

        // Renderers hold a canvas view into this scanout: detach them before
        // the scanout (and its target surface) goes away.
        virtual_terminal_suspend_display();

        _scanout = {};
        _ready   = false;

        return true;
    }

    void framebuffer_console::resume_graphics() {
        if (_ready)
            return;

        if (!create_scanout())
            return;

        _ready = true;

        virtual_terminal_resume_display();
    }

    bool framebuffer_console::attach(framebuffer_renderer& renderer) const {
        return _ready && renderer.attach(_scanout.view(), _font, _visible_height, 0);
    }

    void framebuffer_console::pan(usz offset) {
        (void) _scanout.pan_bytes(offset);
    }

    framebuffer_console* framebuffer_console_display() {
        return display().available() ? &display() : nullptr;
    }

    bool framebuffer_console_init(const boot::boot_info* info) {
        if (info == nullptr || !info->framebuffer.valid())
            return true;

        return display().initialize(info->framebuffer);
    }
} // namespace astia::dev
