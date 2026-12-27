#pragma once

namespace astia::evt {
    class mediator;

    struct descriptor {
        void (*install)(mediator&);
    };

    template <class Derived, class Event>
    struct handler {
        using event_type                               = Event;
        static constexpr typename Event::handler entry = &Derived::handle;

        static void install(mediator&);

        [[gnu::used, gnu::section("astia_evt_handlers")]]
        inline static const astia::evt::descriptor registration{&install};

        [[gnu::used]] static void keep_registration() {
            (void) registration;
        }
    };
} // namespace astia::evt
