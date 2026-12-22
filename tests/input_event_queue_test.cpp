#include "event_queue.hpp"
#include "test.hpp"

using astia::u32;
using astia::input::event_queue;

ASTIA_TEST(input_event_queue_is_fifo) {
    event_queue queue;

    queue.push({ASTIA_INPUT_KEY, 10, 1, ASTIA_INPUT_SHIFT, 0});
    queue.push({ASTIA_INPUT_KEY, 11, 0, 0, 0});

    ASTIA_CHECK(queue.count() == 2);

    astia_input_event event{};

    ASTIA_CHECK(queue.pop(event));
    ASTIA_CHECK(event.type == ASTIA_INPUT_KEY);
    ASTIA_CHECK(event.code == 10);
    ASTIA_CHECK(event.value == 1);
    ASTIA_CHECK(event.modifiers == ASTIA_INPUT_SHIFT);
    ASTIA_CHECK(event.sequence == 1);

    ASTIA_CHECK(queue.pop(event));
    ASTIA_CHECK(event.code == 11);
    ASTIA_CHECK(event.value == 0);
    ASTIA_CHECK(event.sequence == 2);

    ASTIA_CHECK(!queue.pop(event));
}

ASTIA_TEST(input_event_queue_reports_overflow) {
    event_queue queue;

    for (u32 index = 0; index < event_queue::capacity + 3; ++index) {
        queue.push({ASTIA_INPUT_KEY, index, 1, 0, 0});
    }

    ASTIA_CHECK(queue.count() == event_queue::capacity);
    ASTIA_CHECK(queue.dropped() == 3);

    astia_input_event event{};

    ASTIA_CHECK(queue.pop(event));
    ASTIA_CHECK(event.type == ASTIA_INPUT_OVERFLOW);
    ASTIA_CHECK(event.value == 3);

    // The three oldest events were dropped; the rest are in order.
    for (u32 index = 3; index < event_queue::capacity + 3; ++index) {
        ASTIA_CHECK(queue.pop(event));
        ASTIA_CHECK(event.type == ASTIA_INPUT_KEY);
        ASTIA_CHECK(event.code == index);
    }

    ASTIA_CHECK(!queue.pop(event));
}
