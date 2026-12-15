#pragma once

#include <astia/boot.hpp>
#include <astia/dev/mmio.hpp>
#include <astia/gfx/device.hpp>

#include "framebuffer_renderer.hpp"
#include "psf_font.hpp"

namespace astia::dev {
    /// Owns the graphical text surface: the scanout, the font and the pan
    /// callback.  Each virtual terminal attaches its own renderer to the same
    /// canvas; only the visible one writes pixels.
    class framebuffer_console {
        public:
        bool initialize(const boot::framebuffer_info& info);

        bool available() const {
            return _ready;
        }

        /// Attach a renderer in linear mode (no ring aperture), so several
        /// terminals can share the surface without fighting over the pan.
        bool attach(framebuffer_renderer& renderer) const;

        void flush() {
            (void) _scanout.flush();
        }

        /// Renderer pan callback: byte offset from the top of the surface.
        void pan(usz offset);

        private:
        gfx::scanout _scanout{};
        psf_font     _font{};
        u32          _visible_height = 0;
        bool         _ready          = false;
    };

    framebuffer_console* framebuffer_console_display();
    bool                 framebuffer_console_init(const boot::boot_info* info);
} // namespace astia::dev
