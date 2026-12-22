#pragma once

#include <astia/api/input.h>
#include <astia/common.hpp>

namespace astia::input {
    /// Bounded key-event queue shared with userspace.
    ///
    /// Not internally locked: the event device serializes push() from the
    /// input core (possibly interrupt context) and pop() from readers.  A
    /// full queue drops the oldest event and reports the loss once as an
    /// ASTIA_INPUT_OVERFLOW record ahead of the surviving events.
    class event_queue {
        public:
        static constexpr u32 capacity = 256;

        void push(astia_input_event event) {
            event.sequence = ++_sequence;

            if (_count == capacity) {
                _head = (_head + 1) % capacity;

                --_count;
                ++_dropped;
            }

            _events[(_head + _count) % capacity] = event;

            ++_count;
        }

        bool pop(astia_input_event& event) {
            if (_dropped != 0) {
                event =
                    astia_input_event{ASTIA_INPUT_OVERFLOW, 0, _dropped, 0, _sequence};
                _dropped = 0;

                return true;
            }

            if (_count == 0)
                return false;

            event = _events[_head];
            _head = (_head + 1) % capacity;

            --_count;

            return true;
        }

        u32 count() const {
            return _count;
        }

        u32 dropped() const {
            return _dropped;
        }

        private:
        astia_input_event _events[capacity]{};
        u32               _head     = 0;
        u32               _count    = 0;
        u32               _dropped  = 0;
        u64               _sequence = 0;
    };
} // namespace astia::input
