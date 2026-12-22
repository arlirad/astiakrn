#include "vblank_timer.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/timer.hpp>

namespace astia::gfx::detail {
    namespace {
        // Roughly one frame at 60 Hz.
        constexpr u64 vblank_period_ns = 1000000000ull / 60;
    } // namespace

    bool vblank_timer::set(device::vblank_handler handler, void* context) {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            _handler = handler;
            _context = context;
        }

        return handler == nullptr || arm();
    }

    void vblank_timer::clear() {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            _handler = nullptr;
            _context = nullptr;
        }

        (void) core::detail::disarm_timer(this);
    }

    bool vblank_timer::arm() {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_handler == nullptr || _armed)
                return true;

            _armed = true;
        }

        if (!core::detail::arm_timer_callback(this, &vblank_timer::entry,
                                              vblank_period_ns)) {
            arch::interrupt_spinlock_guard guard(_lock);

            _armed = false;

            return false;
        }

        return true;
    }

    void vblank_timer::entry(void* owner) {
        static_cast<vblank_timer*>(owner)->tick();
    }

    void vblank_timer::tick() {
        device::vblank_handler handler = nullptr;
        void*                  context = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            _armed  = false;
            handler = _handler;
            context = _context;
        }

        if (handler != nullptr)
            handler(context);

        if (handler != nullptr)
            (void) arm();
    }
} // namespace astia::gfx::detail
