#pragma once

namespace astia::evt {
    template <class Derived, class Event>
    struct handler {
        using event_type = Event;
        static constexpr typename Event::handler entry = &Derived::handle;
    };
} // namespace astia::evt
