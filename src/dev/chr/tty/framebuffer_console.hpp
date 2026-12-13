#pragma once

#include <astia/boot.hpp>
#include <astia/dev/mmio.hpp>
#include <astia/gfx/device.hpp>

#include "../../console.hpp"
#include "framebuffer_renderer.hpp"

namespace astia::dev {
    class framebuffer_console final : public console_backend {
        public:
        bool initialize(const boot::framebuffer_info& info);

        bool write_byte(u8 byte) override {
            return _renderer.write_byte(byte);
        }

        void flush() override {
            (void) _scanout.flush();
        }

        bool window_size(u32& columns, u32& rows) const override {
            if (!_renderer.ready())
                return false;

            columns = _renderer.columns();
            rows    = _renderer.rows();

            return true;
        }

        /// Renderer pan callback: byte offset from the top of the surface.
        void pan(usz offset);

        bool available() const {
            return _renderer.ready();
        }

        private:
        gfx::scanout         _scanout{};
        psf_font             _font{};
        framebuffer_renderer _renderer{};
    };

    framebuffer_console* framebuffer_console_backend();
    bool                 framebuffer_console_init(const boot::boot_info* info);
    /// Route diagnostic console bytes to the framebuffer once it is mapped.
    bool framebuffer_console_activate();
} // namespace astia::dev
