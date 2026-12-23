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

    /// Pointer button mask bits shared by every pointing transport. The PS/2
    /// mouse's three status bits map onto the first three directly; the
    /// IntelliMouse extension carries the fourth and fifth buttons.
    namespace pointer_button {
        constexpr u8 left    = 1u << 0;
        constexpr u8 right   = 1u << 1;
        constexpr u8 middle  = 1u << 2;
        constexpr u8 extra_1 = 1u << 3;
        constexpr u8 extra_2 = 1u << 4;
    } // namespace pointer_button

    /// One relative pointer sample: motion in screen orientation (x right,
    /// y down), one wheel detent (positive is away from the user) and the
    /// button mask after the sample. Transports normalize their native axes
    /// onto this; the input core forwards it unchanged.
    struct pointer_event {
        i16 dx      = 0;
        i16 dy      = 0;
        i8  wheel   = 0;
        u8  buttons = 0;

        constexpr bool moved() const {
            return dx != 0 || dy != 0 || wheel != 0;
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

    /// Pointer counterpart of event_sink: one relative sample per call.
    struct pointer_sink {
        void* context                     = nullptr;
        bool (*put)(void*, pointer_event) = nullptr;

        bool write(pointer_event event) const {
            return put != nullptr && put(context, event);
        }
    };
} // namespace astia::input
