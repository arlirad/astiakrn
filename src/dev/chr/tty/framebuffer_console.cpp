#include "framebuffer_console.hpp"

#include <astia/gfx/device.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "../../console.hpp"
#include "../../state.hpp"
#include "virtual_terminal.hpp"

extern "C" {
extern const unsigned char _binary_aex2_font_psf_start[];
extern const unsigned char _binary_aex2_font_psf_end[];
}

namespace astia::dev {
    struct framebuffer_console_state {
        framebuffer_console display{};
    };

    namespace {
        framebuffer_console& display() {
            return detail::field(detail::state().framebuffer).display;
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

        if (!prepare_scratch())
            return false;

        // Rebinding runs with console flushes gated, so the scanout is not
        // touched while the renderer moves to the scratch canvas.
        if (!console_handoff_suspend(&framebuffer_console::rebind_to_scratch, this)) {
            release_scratch();

            return false;
        }

        _scanout = {};
        _ready   = false;

        return true;
    }

    void framebuffer_console::resume_graphics() {
        if (_ready)
            return;

        if (!create_scanout()) {
            // Nothing to return to; clear the gate so the console is not
            // wedged.  Renderers keep parsing into the scratch canvas, so
            // the grid survives, but the console stays dark until a later
            // successful handoff.
            console_handoff_resume(nullptr, nullptr);

            return;
        }

        _ready = true;

        // Rebind and repaint with flushes still gated, then let flushes
        // through again.
        console_handoff_resume(&framebuffer_console::rebind_to_scanout, this);

        release_scratch();
    }

    bool framebuffer_console::prepare_scratch() {
        if (_scratch_frame != 0)
            return true;

        const usz bytes = static_cast<usz>(_info.pitch) * _info.height;
        const usz pages = (bytes + mm::page_size - 1) / mm::page_size;
        const u64 frame = mm::kernel_frames().alloc(pages);

        if (frame == mm::allocator::invalid_frame)
            return false;

        if (!_scratch_mapping.map(
                frame, pages * mm::page_size,
                mm::mapping_flags::present | mm::mapping_flags::writable |
                    mm::mapping_flags::global | mm::mapping_flags::no_execute)) {
            mm::kernel_frames().release(frame, pages);

            return false;
        }

        _scratch_frame  = frame;
        _scratch_pages  = pages;
        _scratch_canvas = {};
        _scratch_canvas.pixels =
            static_cast<volatile void*>(_scratch_mapping.mapped_address());
        _scratch_canvas.width  = _info.width;
        _scratch_canvas.height = _info.height;
        _scratch_canvas.pitch  = _info.pitch;
        _scratch_canvas.format = _info.pixel_format;

        return true;
    }

    void framebuffer_console::release_scratch() {
        if (_scratch_frame == 0)
            return;

        _scratch_mapping.release();
        mm::kernel_frames().release(_scratch_frame, _scratch_pages);

        _scratch_frame  = 0;
        _scratch_pages  = 0;
        _scratch_canvas = {};
    }

    bool framebuffer_console::rebind_to_scratch(void* context) {
        auto* console = static_cast<framebuffer_console*>(context);

        virtual_terminal_rebind_display(console->_scratch_canvas, false);

        return true;
    }

    bool framebuffer_console::rebind_to_scanout(void* context) {
        auto* console = static_cast<framebuffer_console*>(context);

        virtual_terminal_rebind_display(console->_scanout.view(), true);

        return true;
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
