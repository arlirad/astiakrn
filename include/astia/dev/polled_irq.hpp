#pragma once

#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/timer.hpp>

namespace astia::dev {
    /// Timer-backed interrupt source, used when the platform has no usable
    /// hardware IRQ.  The owner arms it with the callback that services the
    /// device; the callback runs from the timer tick until stop() returns.
    /// Header-only so host tests drive the same code the kernel runs.
    class polled_irq {
        public:
        using callback = void (*)(void* context);

        void configure(callback entry, void* context) {
            _entry   = entry;
            _context = context;
        }

        /// Arms the periodic callback.  The first arm wins; a second call
        /// while running is a no-op that reports success.
        bool start(u32 interval_ms) {
            if (_entry == nullptr)
                return false;

            if (_enabled.exchange(true, astia::memory_order::acq_rel))
                return true;

            _interval_ms = interval_ms == 0 ? 1 : interval_ms;
            const u32 hz = astia::arch::timer_hz();
            const u64 ticks =
                hz == 0 ? 0 : (static_cast<astia::u64>(_interval_ms) * hz + 999) / 1000;

            if (ticks == 0 || !astia::core::detail::arm_timer_callback(
                                  this, &polled_irq::tick, ticks)) {
                _enabled.store(false, astia::memory_order::release);

                return false;
            }

            return true;
        }

        /// Disarms and waits for a callback the timer already dequeued, so the
        /// caller may release whatever the callback touches afterwards.
        void stop() {
            _enabled.store(false, astia::memory_order::release);
            (void) astia::core::detail::quiesce_timer(this);
            _enabled.store(false, astia::memory_order::release);
        }

        bool running() const {
            return _enabled.load(astia::memory_order::acquire);
        }

        private:
        static void tick(void* context) {
            auto* self = static_cast<polled_irq*>(context);

            if (self == nullptr || !self->_enabled.load(astia::memory_order::acquire))
                return;

            if (self->_entry != nullptr)
                self->_entry(self->_context);

            if (!self->_enabled.load(astia::memory_order::acquire))
                return;

            const astia::u32 hz = astia::arch::timer_hz();

            if (hz == 0)
                return;

            const astia::u64 ticks =
                (static_cast<astia::u64>(self->_interval_ms) * hz + 999) / 1000;

            (void) astia::core::detail::arm_timer_callback(self, &polled_irq::tick,
                                                           ticks == 0 ? 1 : ticks);
        }

        callback            _entry       = nullptr;
        void*               _context     = nullptr;
        u32                 _interval_ms = 1;
        astia::atomic<bool> _enabled{false};
    };
} // namespace astia::dev
