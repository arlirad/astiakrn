#pragma once

#include <astia/input/event.hpp>
#include <astia/input/key.hpp>

#include "keymap.hpp"

namespace astia::input {
    /// Receives every normalized key edge after the core updated its state.
    using event_publisher = void (*)(key code, bool pressed, const modifiers& state);

    /// Receives every normalized pointer sample.
    using pointer_publisher = void (*)(pointer_event event);

    /// Install the userspace event sink.  The event device registers itself at
    /// init; host tests can capture events with their own publisher.
    void set_event_publisher(event_publisher publisher);
    void set_pointer_publisher(pointer_publisher publisher);
} // namespace astia::input
