#include <astia/core/sem.hpp>

#include "support/test.hpp"

namespace {
    astia::core::task<void> sem_worker(astia::core::sem& sem, int id, int* order,
                                       int& next) {
        auto token = co_await sem.acquire();
        if (!token)
            co_return astia::error_t::enone;

        order[next++] = id;

        sem.release();

        co_return astia::error_t::enone;
    }

    astia::core::task<void> mutex_worker(astia::core::mutex& mutex, int id, int* order,
                                         int& next) {
        auto token = co_await mutex.lock();
        if (!token)
            co_return astia::error_t::enone;

        order[next++] = id;

        mutex.unlock(token.value);

        co_return astia::error_t::enone;
    }

    template <typename... Tasks>
    void drive(Tasks&... tasks) {
        auto all_done = [](auto&... values) { return (values.done() && ...); };

        while (!all_done(tasks...)) {
            if (astia::core::drain_resumes() != 0)
                continue;

            (tasks.resume(), ...);
        }

        // A release may have queued a continuation after the last resume.
        astia::core::drain_resumes();
    }
} // namespace

ASTIA_TEST(sem_wakes_waiters_in_fifo_order) {
    astia::core::sem sem(1);

    int order[3]{};
    int next = 0;

    auto first  = sem_worker(sem, 1, order, next);
    auto second = sem_worker(sem, 2, order, next);
    auto third  = sem_worker(sem, 3, order, next);

    first.resume();
    second.resume();
    third.resume();

    drive(first, second, third);

    ASTIA_CHECK(next == 3);
    ASTIA_CHECK(order[0] == 1);
    ASTIA_CHECK(order[1] == 2);
    ASTIA_CHECK(order[2] == 3);
    ASTIA_CHECK(sem.count() == 1);
    ASTIA_CHECK(sem.waiters() == 0);
}

ASTIA_TEST(sem_release_without_waiters_keeps_counting) {
    astia::core::sem sem(0);

    ASTIA_CHECK(!sem.try_acquire());
    ASTIA_CHECK(sem.count() == 0);

    sem.release();
    sem.release();

    ASTIA_CHECK(sem.count() == 2);
    ASTIA_CHECK(sem.try_acquire());
    ASTIA_CHECK(sem.count() == 1);
    ASTIA_CHECK(sem.waiters() == 0);
}

ASTIA_TEST(mutex_serialises_and_hands_the_lock_to_the_next_waiter) {
    astia::core::mutex mutex;

    auto held = mutex.try_lock();

    ASTIA_CHECK(held.valid());

    int order[2]{};
    int next = 0;

    auto second = mutex_worker(mutex, 2, order, next);
    auto third  = mutex_worker(mutex, 3, order, next);

    second.resume();
    third.resume();

    ASTIA_CHECK(mutex.locked());
    ASTIA_CHECK(mutex.waiters() == 2);
    ASTIA_CHECK(next == 0);

    mutex.unlock(held);

    drive(second, third);

    ASTIA_CHECK(next == 2);
    ASTIA_CHECK(order[0] == 2);
    ASTIA_CHECK(order[1] == 3);
    ASTIA_CHECK(!mutex.locked());
    ASTIA_CHECK(mutex.waiters() == 0);
}

ASTIA_TEST(mutex_try_lock_reports_the_held_lock) {
    astia::core::mutex mutex;

    auto token = mutex.try_lock();

    ASTIA_CHECK(token.valid());
    ASTIA_CHECK(mutex.locked());
    ASTIA_CHECK(!mutex.try_lock().valid());

    mutex.unlock(token);

    ASTIA_CHECK(!mutex.locked());
}

ASTIA_TEST(permit_carries_its_owner) {
    astia::core::mutex mutex;

    auto token = mutex.try_lock();

    ASTIA_CHECK(token.valid());

    astia::core::permit moved(token);

    ASTIA_CHECK(token.valid());
    ASTIA_CHECK(moved.valid());

    // A foreign permit must not unlock this mutex.
    astia::core::mutex other;

    other.unlock(moved);

    ASTIA_CHECK(mutex.locked());
    ASTIA_CHECK(!other.locked());

    mutex.unlock(astia::core::permit{});
    ASTIA_CHECK(mutex.locked());
}
