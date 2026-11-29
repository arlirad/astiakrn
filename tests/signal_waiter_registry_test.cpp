// Pins the signal waiter-ownership contract: a wake extracts a retained
// reference and a registration ticket under the registry lock, then verifies
// the registration before acting.  A waiter that detaches, is reaped, or is
// replaced in its slot must never be woken through stale memory.  The
// shipping registry is driven directly so the test does not need the
// scheduler or QEMU.

#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/shptr.hpp>

#include "../src/proc/process.hpp"
#include "../src/proc/signal_waiter_registry.hpp"
#include "../src/proc/thread.hpp"
#include "support/test.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::mm::heap {
    void free(void*) {}
} // namespace astia::mm::heap

namespace astia::proc {
    // detach() calls these only for a thread that still has an owning
    // process; this test uses ownerless records, so the stubs exist only to
    // satisfy the linker.
    mm::shptr<thread> process::take_thread(thread*) {
        return {};
    }

    void process::release_thread_stack(thread*) {}

    void defer_dead_thread(const mm::shptr<thread>&) {}
} // namespace astia::proc

namespace {
    using registry = astia::proc::signal_waiter_registry;
    using thread   = astia::proc::thread;

    astia::mm::shptr<thread> make_waiter(astia::proc::tid_t id) {
        return astia::mm::shptr<thread>(new thread(nullptr, id));
    }
} // namespace

ASTIA_TEST(signal_registry_wake_keeps_detached_waiter_alive) {
    registry waiters;
    auto     waiter_ref = make_waiter(1);
    auto*    waiter     = waiter_ref.get();

    ASTIA_CHECK(waiters.add(waiter_ref));
    ASTIA_CHECK(waiter->detach() == 0);
    waiter->state(astia::proc::thread_state::dead);

    // Detach + exit + reclaim: the process table drops its owning reference.
    // Only the registry reference keeps the record valid for the wake path.
    waiter_ref = {};

    astia::proc::signal_wake wake_list[astia::proc::signal_waiter_capacity]{};
    const astia::u32 count = waiters.wake(wake_list, astia::proc::signal_waiter_capacity);

    ASTIA_CHECK(count == 1);
    ASTIA_CHECK(wake_list[0].value.get() == waiter);
    ASTIA_CHECK(wake_list[0].value->tid() == 1);
    ASTIA_CHECK(waiters.registration_current(wake_list[0].registration,
                                             wake_list[0].value.get()));
    ASTIA_CHECK(!wake_list[0].value->wake_wait());
}

ASTIA_TEST(signal_registry_wake_after_teardown_is_a_noop) {
    registry waiters;
    auto     waiter_ref = make_waiter(2);
    auto*    waiter     = waiter_ref.get();

    ASTIA_CHECK(waiters.add(waiter_ref));

    astia::proc::signal_wake wake_list[astia::proc::signal_waiter_capacity]{};

    ASTIA_CHECK(waiters.wake(wake_list, astia::proc::signal_waiter_capacity) == 1);

    astia::mm::shptr<thread> removed[astia::proc::signal_waiter_capacity];

    ASTIA_CHECK(waiters.remove(waiter, removed, astia::proc::signal_waiter_capacity) ==
                1);

    ASTIA_CHECK(waiter->detach() == 0);
    waiter->state(astia::proc::thread_state::dead);

    waiter_ref = {};
    removed[0] = {};

    // The extracted wake is the only remaining owner.  Its registration is
    // gone, so the wake is skipped without dereferencing freed storage.
    ASTIA_CHECK(!waiters.registration_current(wake_list[0].registration,
                                              wake_list[0].value.get()));
    ASTIA_CHECK(wake_list[0].value->tid() == 2);
    ASTIA_CHECK(!wake_list[0].value->wake_wait());
}

ASTIA_TEST(signal_registry_reused_slot_rejects_old_registration) {
    registry waiters;
    auto     waiter_ref = make_waiter(3);
    auto*    waiter     = waiter_ref.get();

    ASTIA_CHECK(waiters.add(waiter_ref));

    astia::proc::signal_wake old_wake[1]{};

    ASTIA_CHECK(waiters.wake(old_wake, 1) == 1);

    astia::mm::shptr<thread> removed[astia::proc::signal_waiter_capacity];

    ASTIA_CHECK(waiters.remove(waiter, removed, astia::proc::signal_waiter_capacity) ==
                1);

    removed[0] = {};

    // The same thread registers again and reuses the slot.  The old ticket
    // must not read as the new registration, and the old pending latch must
    // not leak into it.
    ASTIA_CHECK(waiters.add(waiter_ref));

    astia::proc::signal_wake current[1]{};

    ASTIA_CHECK(waiters.snapshot(current, 1) == 1);
    ASTIA_CHECK(current[0].registration.slot == old_wake[0].registration.slot);
    ASTIA_CHECK(current[0].registration.ticket != old_wake[0].registration.ticket);
    ASTIA_CHECK(!waiters.registration_current(old_wake[0].registration, waiter));
    ASTIA_CHECK(waiters.registration_current(current[0].registration, waiter));
    ASTIA_CHECK(!waiters.consume_wake(waiter));
    ASTIA_CHECK(waiters.wake(current, 1) == 1);
    ASTIA_CHECK(waiters.consume_wake(waiter));
}

ASTIA_TEST(signal_registry_repeated_register_wake_teardown_cycles) {
    registry waiters;

    for (astia::u32 i = 0; i < 256; ++i) {
        auto  waiter_ref = make_waiter(i + 1);
        auto* waiter     = waiter_ref.get();

        ASTIA_CHECK(waiters.add(waiter_ref));

        astia::proc::signal_wake wake_list[1]{};

        ASTIA_CHECK(waiters.wake(wake_list, 1) == 1);

        astia::mm::shptr<thread> removed[1];

        ASTIA_CHECK(waiters.remove(waiter, removed, 1) == 1);
        ASTIA_CHECK(waiter->detach() == 0);
        waiter->state(astia::proc::thread_state::dead);

        waiter_ref = {};
        removed[0] = {};

        ASTIA_CHECK(!waiters.registration_current(wake_list[0].registration,
                                                  wake_list[0].value.get()));
        ASTIA_CHECK(wake_list[0].value->tid() == i + 1);
    }
}

ASTIA_TEST(signal_registry_concurrent_register_wake_teardown) {
    registry                waiters;
    std::mutex              lock;
    std::atomic<bool>       start{false};
    std::atomic<astia::u32> finished{0};

    constexpr astia::u32 rounds = 512;

    auto register_and_tear_down = [&](astia::u32 base) {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        for (astia::u32 i = 0; i < rounds; ++i) {
            auto waiter_ref = make_waiter(base + i);

            {
                std::lock_guard guard(lock);

                (void) waiters.add(waiter_ref);
            }

            (void) waiter_ref->detach();
            waiter_ref->state(astia::proc::thread_state::dead);

            astia::mm::shptr<thread> removed[1];

            {
                std::lock_guard guard(lock);

                (void) waiters.remove(waiter_ref.get(), removed, 1);
            }

            waiter_ref = {};
        }

        finished.fetch_add(1, std::memory_order_release);
    };

    auto wake_repeatedly = [&] {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        while (finished.load(std::memory_order_acquire) < 2) {
            astia::proc::signal_wake wake_list[astia::proc::signal_waiter_capacity]{};
            astia::u32               count;

            {
                std::lock_guard guard(lock);

                count = waiters.wake(wake_list, astia::proc::signal_waiter_capacity);
            }

            for (astia::u32 i = 0; i < count; ++i) {
                bool current;

                {
                    std::lock_guard guard(lock);

                    current = waiters.registration_current(wake_list[i].registration,
                                                           wake_list[i].value.get());
                }

                if (current)
                    (void) wake_list[i].value->wake_wait();
            }
        }
    };

    std::thread first_teardown(register_and_tear_down, 0);
    std::thread second_teardown(register_and_tear_down, rounds);
    std::thread first_waker(wake_repeatedly);
    std::thread second_waker(wake_repeatedly);

    start.store(true, std::memory_order_release);

    first_teardown.join();
    second_teardown.join();
    first_waker.join();
    second_waker.join();

    ASTIA_CHECK(finished.load(std::memory_order_acquire) == 2);
}
