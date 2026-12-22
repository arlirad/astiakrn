#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/gfx/device.hpp>

namespace astia::gfx::detail {
    /// Periodic vblank source for framebuffer devices that have no display
    /// interrupt of their own.  The callback runs in timer-interrupt context,
    /// so the bound handler must obey the same rules as a real vblank IRQ.
    class vblank_timer {
        public:
        bool set(device::vblank_handler handler, void* context);
        void clear();

        private:
        static void entry(void* owner);

        bool arm();
        void tick();

        device::vblank_handler _handler = nullptr;
        void*                  _context = nullptr;
        bool                   _armed   = false;
        core::spinlock         _lock;
    };
} // namespace astia::gfx::detail
