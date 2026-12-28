#include <astia/evt/mediator.hpp>

#include "support/test.hpp"

namespace {
    struct value_event {
        using handler = void (*)(int&, int);

        static void invoke(handler call, int& out, int value) {
            call(out, value);
        }
    };

    struct set_value_handler {
        using event_type = value_event;

        static void handle(int& out, int value) {
            out = value;
        }

        static constexpr value_event::handler entry = &handle;
    };

    struct increment_handler {
        using event_type = value_event;

        static void handle(int& out, int value) {
            out += value;
        }

        static constexpr value_event::handler entry = &handle;
    };
} // namespace

ASTIA_TEST(evt_mediator_subscribe_and_notify) {
    astia::evt::mediator mediator;
    auto                 subscription = mediator.subscribe<set_value_handler>();

    int value = 0;

    mediator.notify<value_event>(value, 42);
    ASTIA_CHECK(value == 42);

    subscription.reset();

    int after = 0;

    mediator.notify<value_event>(after, 7);
    ASTIA_CHECK(after == 0);
}

ASTIA_TEST(evt_mediator_reuses_channel_for_event) {
    astia::evt::mediator mediator;
    auto                 first  = mediator.subscribe<increment_handler>();
    auto                 second = mediator.subscribe<increment_handler>();

    int value = 0;

    mediator.notify<value_event>(value, 1);
    ASTIA_CHECK(value == 2);

    first.reset();

    int after_first = 0;

    mediator.notify<value_event>(after_first, 1);
    ASTIA_CHECK(after_first == 1);

    second.reset();

    int after_second = 0;

    mediator.notify<value_event>(after_second, 1);
    ASTIA_CHECK(after_second == 0);
}
