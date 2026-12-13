#pragma once

#include <astia/arch/timer.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/timer.hpp>

namespace astia::core {
    /// A child cancellation token that is cancelled once after `nanoseconds`.
    /// The attached wake completion is what a blocking wait observes, so a
    /// timeout wakes the same path an explicit cancellation does.
    class timeout_source final {
        public:
        timeout_source(cltoken parent, u64 nanoseconds)
            : _parent(parent),
              _source(parent.source() != nullptr ? *parent.source() : unrestricted_source,
                      clsource::child_tag{}) {
            if (nanoseconds == 0)
                return;

            _wake_slot.signal = &_wake;

            _source.attach_wake(_wake_slot);

            _armed = detail::arm_timer_callback(this, &expire, nanoseconds);
        }

        ~timeout_source() {
            if (_armed) {
                (void) detail::disarm_timer(this);
                _source.detach_wake(_wake_slot);
            }
        }

        timeout_source(const timeout_source&)            = delete;
        timeout_source& operator=(const timeout_source&) = delete;

        cltoken token() const {
            return _armed ? _source.token() : _parent;
        }

        bool expired() const {
            return _fired;
        }

        private:
        static void expire(void* owner) {
            auto* value = static_cast<timeout_source*>(owner);

            value->_fired = true;

            (void) value->_source.cancel(cancel_reason::timeout);
        }

        cltoken           _parent;
        clsource          _source;
        completion<u8>    _wake{};
        wake_registration _wake_slot{};
        bool              _armed = false;
        bool              _fired = false;
    };
} // namespace astia::core
