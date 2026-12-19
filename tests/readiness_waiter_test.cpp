#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>
#include <astia/mm/share.hpp>

#include "../src/fs/readiness_waiter.hpp"
#include "arena.hpp"
#include "support/test.hpp"
using astia::operator""_mib;

namespace {
    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    void init_world() {
        astia_test::map_arena();

        static bool ready = false;
        if (ready)
            return;

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        static astia::u8 region[1_mib];

        astia::mm::heap::configure(region, sizeof(region), fake_map);
        astia::mm::heap::init();

        ready = true;
    }

    astia::mm::shptr<astia::proc::thread> make_thread(astia::proc::tid_t id) {
        return astia::mm::share<astia::proc::thread>(nullptr, id);
    }
} // namespace

ASTIA_TEST(readiness_waiter_dedups_by_thread_pointer) {
    init_world();

    astia::fs::readiness_waiter_registry registry;
    auto                                 first  = make_thread(1);
    auto                                 second = make_thread(2);

    ASTIA_CHECK(first && second);
    ASTIA_CHECK(registry.add(first, false, 0));
    // Re-adding the same thread must not take a second slot.
    ASTIA_CHECK(registry.add(first, false, 0));
    ASTIA_CHECK(registry.add(second, false, 0));

    astia::fs::waiter_wake wakes[4];

    ASTIA_CHECK(registry.wake(wakes, 4) == 2);
}

ASTIA_TEST(readiness_waiter_remove_moves_ownership_out) {
    init_world();

    astia::fs::readiness_waiter_registry registry;
    auto                                 thread = make_thread(3);

    ASTIA_CHECK(registry.add(thread, false, 0));

    astia::mm::shptr<astia::proc::thread> removed[2];

    ASTIA_CHECK(registry.remove(thread.get(), removed, 2) == 1);
    ASTIA_CHECK(removed[0].get() == thread.get());
    // The registry no longer holds it, and the moved-out handle stays valid.
    ASTIA_CHECK(registry.remove(thread.get(), removed, 2) == 0);
    ASTIA_CHECK(removed[0]);
}

ASTIA_TEST(readiness_waiter_consumes_a_wake_once) {
    init_world();

    astia::fs::readiness_waiter_registry registry;
    auto                                 thread = make_thread(4);

    ASTIA_CHECK(registry.add(thread, false, 0));
    ASTIA_CHECK(!registry.consume_wake(thread.get()));

    astia::fs::waiter_wake wakes[1];

    ASTIA_CHECK(registry.wake(wakes, 1) == 1);
    ASTIA_CHECK(wakes[0].value.get() == thread.get());
    ASTIA_CHECK(wakes[0].registration.valid());
    ASTIA_CHECK(registry.consume_wake(thread.get()));
    ASTIA_CHECK(!registry.consume_wake(thread.get()));
}

ASTIA_TEST(readiness_waiter_expires_only_timed_entries) {
    init_world();

    astia::fs::readiness_waiter_registry registry;
    auto                                 timed   = make_thread(5);
    auto                                 untimed = make_thread(6);

    ASTIA_CHECK(registry.add(timed, true, 100));
    ASTIA_CHECK(registry.add(untimed, false, 0));

    astia::fs::waiter_wake wakes[2];

    ASTIA_CHECK(registry.expire(99, wakes, 2) == 0);
    ASTIA_CHECK(!registry.timed_out(timed.get()));

    ASTIA_CHECK(registry.expire(100, wakes, 2) == 1);
    ASTIA_CHECK(wakes[0].value.get() == timed.get());
    ASTIA_CHECK(registry.timed_out(timed.get()));
    ASTIA_CHECK(!registry.timed_out(untimed.get()));

    // Expiry latches, and its wake is consumed exactly once.
    ASTIA_CHECK(registry.expire(200, wakes, 2) == 0);
    ASTIA_CHECK(registry.consume_wake(timed.get()));
    ASTIA_CHECK(!registry.consume_wake(timed.get()));
    ASTIA_CHECK(registry.timed_out(timed.get()));
}

ASTIA_TEST(readiness_waiter_registration_is_fenced_by_ticket) {
    init_world();

    astia::fs::readiness_waiter_registry registry;
    auto                                 first = make_thread(7);

    ASTIA_CHECK(registry.add(first, false, 0));

    astia::fs::waiter_wake wakes[1];

    ASTIA_CHECK(registry.wake(wakes, 1) == 1);

    const astia::fs::waiter_registration stale = wakes[0].registration;

    ASTIA_CHECK(registry.registration_current(stale, first.get()));

    astia::mm::shptr<astia::proc::thread> removed[1];

    ASTIA_CHECK(registry.remove(first.get(), removed, 1) == 1);

    // The slot is reused, but the ticket fences the stale registration.
    auto second = make_thread(8);

    ASTIA_CHECK(registry.add(second, false, 0));
    ASTIA_CHECK(!registry.registration_current(stale, second.get()));
    ASTIA_CHECK(!registry.registration_current(stale, first.get()));
}
