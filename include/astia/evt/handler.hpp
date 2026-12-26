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

        static constexpr astia::evt::descriptor registration_descriptor{&install};

        [[gnu::used, gnu::section("astia_evt_handlers")]]
        inline static const astia::evt::descriptor* const registration{
            &registration_descriptor};

        [[gnu::used]] static void keep_registration() {
            (void) registration;
        }
    };
} // namespace astia::evt
