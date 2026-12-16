#pragma once

#include <astia/input/key.hpp>

namespace astia::input {
    /// One normalized key transition. Transports emit press and release edges
    /// only; the input core owns held-key tracking and typematic repeat.
    struct key_event {
        key  code    = key::none;
        bool pressed = false;

        constexpr bool valid() const {
            return code != key::none;
        }
    };

    /// Transport-neutral event sink. Drivers emit normalized press/release
    /// edges here; the kernel input core (or a test capture) consumes them.
    struct event_sink {
        void* context                 = nullptr;
        bool (*put)(void*, key_event) = nullptr;
        void (*reset)(void*)          = nullptr;

        bool write(key_event event) const {
            return put != nullptr && put(context, event);
        }

        /// Tells the consumer that the transport lost synchronization, so it
        /// can forget held keys before the next report.
        void desync() const {
            if (reset != nullptr)
                reset(context);
        }
    };
} // namespace astia::input
