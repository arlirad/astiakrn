#pragma once

#include <astia/boot.hpp>
#include <astia/dev/mmio.hpp>
#include <astia/gfx/device.hpp>
#include <astia/mm/kernel_mapping.hpp>

#include "framebuffer_renderer.hpp"
#include "psf_font.hpp"

namespace astia::dev {
    /// Owns the graphical text surface: the scanout, the font and the pan
    /// callback.  Each virtual terminal attaches its own renderer to the same
    /// canvas; only the visible one writes pixels.
    ///
    /// It is also the console owner of the display: a userspace master asks it
    /// to suspend (renderers detached, scanout released) and later resume
    /// (scanout recreated, renderers reattached and repainted).
    class framebuffer_console final : public gfx::console_owner {
        public:
        bool initialize(const boot::framebuffer_info& info);

        bool available() const {
            return _ready;
        }

        bool suspend_graphics() override;
        void resume_graphics() override;

        /// Attach a renderer in linear mode (no ring aperture), so several
        /// terminals can share the surface without fighting over the pan.
        bool attach(framebuffer_renderer& renderer) const;

        void flush() {
            (void) _scanout.flush();
        }

        /// Renderer pan callback: byte offset from the top of the surface.
        void pan(usz offset);

        private:
        bool create_scanout();
        bool prepare_scratch();
        void release_scratch();

        static bool rebind_to_scratch(void* context);
        static bool rebind_to_scanout(void* context);

        gfx::scanout           _scanout{};
        psf_font               _font{};
        boot::framebuffer_info _info{};
        gfx::canvas            _scratch_canvas{};
        mm::kernel_mapping     _scratch_mapping{};
        u64                    _scratch_frame  = 0;
        usz                    _scratch_pages  = 0;
        u32                    _visible_height = 0;
        bool                   _ready          = false;
    };

    framebuffer_console* framebuffer_console_display();
    bool                 framebuffer_console_init(const boot::boot_info* info);
} // namespace astia::dev
