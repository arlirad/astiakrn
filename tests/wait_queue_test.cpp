#include <astia/core/timeout.hpp>
#include <astia/core/wait_queue.hpp>

#include "support/test.hpp"
#include "support/timer_host.hpp"

namespace {
    using astia::u32;
    using astia::u64;

    constexpr u32 readable_event = 1;
    constexpr u32 writable_event = 2;

    struct outcome {
        bool           completed = false;
        bool           ok        = false;
        u32            mask      = 0;
        astia::error_t error     = astia::error_t::enone;
    };

    astia::core::task<void> waiter(astia::core::wait_queue& queue, u32 events,
                                   astia::core::cltoken token, outcome& out) {
        const u64 generation = queue.generation();

        auto result = co_await queue.wait(events, generation, token);

        out.completed = true;

        if (!result) {
            out.error = result.error;
        }
        else {
            out.ok   = true;
            out.mask = result.value;
        }

        co_return astia::error_t::enone;
    }

    template <typename... Tasks>
    void drive(Tasks&... tasks) {
        auto all_done = [](auto&... values) { return (values.done() && ...); };

        while (!all_done(tasks...)) {
            if (astia::core::drain_resumes() == 0)
                break;
        }
    }
} // namespace

ASTIA_TEST(wait_queue_wakes_matching_waiters) {
    astia::core::wait_queue queue;

    outcome first_out{};
    outcome second_out{};

    auto first  = waiter(queue, readable_event, {}, first_out);
    auto second = waiter(queue, writable_event, {}, second_out);

    first.resume();
    second.resume();

    ASTIA_CHECK(queue.waiters() == 2);

    queue.wake(readable_event);

    drive(first, second);

    ASTIA_CHECK(first_out.completed && first_out.ok);
    ASTIA_CHECK(first_out.mask == readable_event);
    ASTIA_CHECK(!second_out.completed);
    ASTIA_CHECK(queue.waiters() == 1);

    queue.wake();

    drive(first, second);

    ASTIA_CHECK(second_out.completed && second_out.ok);
    ASTIA_CHECK(second_out.mask == writable_event);
    ASTIA_CHECK(queue.waiters() == 0);
}

ASTIA_TEST(wait_queue_wakes_interleaved_matching_waiters_in_order) {
    astia::core::wait_queue queue;

    outcome first_out{};
    outcome middle_out{};
    outcome last_out{};

    auto first  = waiter(queue, readable_event, {}, first_out);
    auto middle = waiter(queue, writable_event, {}, middle_out);
    auto last   = waiter(queue, readable_event, {}, last_out);

    first.resume();
    middle.resume();
    last.resume();

    ASTIA_CHECK(queue.waiters() == 3);

    queue.wake(readable_event);

    drive(first, middle, last);

    ASTIA_CHECK(first_out.completed && first_out.ok);
    ASTIA_CHECK(first_out.mask == readable_event);
    ASTIA_CHECK(last_out.completed && last_out.ok);
    ASTIA_CHECK(last_out.mask == readable_event);
    ASTIA_CHECK(!middle_out.completed);
    ASTIA_CHECK(queue.waiters() == 1);

    queue.wake(writable_event);

    drive(first, middle, last);

    ASTIA_CHECK(middle_out.completed && middle_out.ok);
    ASTIA_CHECK(middle_out.mask == writable_event);
    ASTIA_CHECK(queue.waiters() == 0);
}

ASTIA_TEST(wait_queue_cancel_wakes_every_registered_waiter) {
    astia::core::wait_queue queue;
    astia::core::clsource   source;

    outcome first_out{};
    outcome second_out{};

    auto first  = waiter(queue, readable_event, source.token(), first_out);
    auto second = waiter(queue, writable_event, source.token(), second_out);

    first.resume();
    second.resume();

    ASTIA_CHECK(queue.waiters() == 2);

    source.cancel();

    drive(first, second);

    ASTIA_CHECK(first_out.completed && !first_out.ok);
    ASTIA_CHECK(first_out.error == astia::error_t::ecanceled);
    ASTIA_CHECK(second_out.completed && !second_out.ok);
    ASTIA_CHECK(second_out.error == astia::error_t::ecanceled);
    ASTIA_CHECK(queue.waiters() == 0);
}

ASTIA_TEST(wait_queue_timeout_returns_canceled) {
    astia::test::timer_reset();

    astia::core::wait_queue queue;

    astia::core::timeout_source timeout({}, 1'000'000);

    outcome out{};

    auto task = waiter(queue, readable_event, timeout.token(), out);

    task.resume();

    ASTIA_CHECK(queue.waiters() == 1);

    astia::test::timer_advance(2);

    drive(task);

    ASTIA_CHECK(out.completed && !out.ok);
    ASTIA_CHECK(out.error == astia::error_t::ecanceled);
    ASTIA_CHECK(timeout.expired());
    ASTIA_CHECK(queue.waiters() == 0);
}

ASTIA_TEST(wait_queue_wake_before_wait_returns_immediately) {
    astia::core::wait_queue queue;

    const u64 generation = queue.generation();

    queue.wake(readable_event);

    auto task = queue.wait(readable_event, generation);

    task.resume();

    ASTIA_CHECK(task.done());
    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 0);
}

ASTIA_TEST(wait_queue_canceled_token_returns_ecanceled) {
    astia::core::wait_queue queue;
    astia::core::clsource   source;

    ASTIA_CHECK(source.cancel());

    auto task = queue.wait(readable_event, queue.generation(), source.token());

    task.resume();

    ASTIA_CHECK(task.done());
    ASTIA_CHECK(task.failed());
    ASTIA_CHECK(task.error() == astia::error_t::ecanceled);
    ASTIA_CHECK(queue.waiters() == 0);
}
