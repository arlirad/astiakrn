// Pins the thread-table snapshot contract.  thread_at() must copy a slot
// under the lifecycle lock: the same lock serialises add_thread(),
// take_thread(), and release_thread(), so a concurrent reap cannot tear the
// slot or retain a reference after the last owner dropped it.
//
// The stress test runs real host threads and is deterministic (a start barrier
// plus fixed iteration counts, no sleeps).  Under TSan the unlocked version
// reports the data race on the slot's control pointer.

#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>
#include <astia/sysvars.hpp>

#include "../src/proc/limits.hpp"
#include "../src/proc/process.hpp"
#include "../src/proc/thread.hpp"
#include "support/test.hpp"

#include <atomic>
#include <cstring>
#include <new>
#include <thread>

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::mm::heap {
    optional<u8*> alloc_zeroed(usz bytes) {
        auto* value = static_cast<u8*>(::operator new(bytes, std::nothrow));
        if (value == nullptr)
            return {};

        std::memset(value, 0, bytes);

        return value;
    }

    void free(void* value) {
        ::operator delete(value);
    }
} // namespace astia::mm::heap

namespace astia::proc {
    cwd_context::cwd_context() = default;
} // namespace astia::proc

namespace astia::mm {
    address_space::~address_space() {}
} // namespace astia::mm

namespace {
    constexpr astia::u32 observed_slots = 256;

    using astia::mm::shptr;
    using astia::proc::process;
    using astia::proc::thread;
    using astia::proc::thread_state;

    template <typename Storage>
    process* make_process(Storage& storage) {
        return ::new (static_cast<void*>(&storage))
            process(astia::pid_from_raw(1), astia::pid_from_raw(0), "thread-at-test");
    }

    shptr<thread> make_thread(process& owner, astia::u32 id) {
        return shptr<thread>(new thread(&owner, id));
    }

    void wait_for_start(const std::atomic<bool>& start) {
        while (!start.load(std::memory_order_acquire)) {
        }
    }
} // namespace

ASTIA_TEST(thread_at_returns_a_live_thread_for_an_occupied_slot) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    auto value = make_thread(*p, 42);

    ASTIA_CHECK(p->add_thread(value));

    const auto snapshot = p->thread_at(0);

    ASTIA_CHECK(snapshot);
    ASTIA_CHECK(snapshot.get() == value.get());
    ASTIA_CHECK(snapshot->tid() == 42);
    ASTIA_CHECK(snapshot->owner() == p);
    ASTIA_CHECK(snapshot->state() != thread_state::dead);

    ASTIA_CHECK(p->take_thread(value.get()).get() == value.get());
}

ASTIA_TEST(thread_at_keeps_the_thread_alive_after_the_slot_is_cleared) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    auto value = make_thread(*p, 43);

    ASTIA_CHECK(p->add_thread(value));

    const auto snapshot = p->thread_at(0);

    ASTIA_CHECK(snapshot);

    const auto removed = p->take_thread(value.get());

    ASTIA_CHECK(removed.get() == value.get());
    ASTIA_CHECK(!p->thread_at(0));
    ASTIA_CHECK(snapshot->tid() == 43);
    ASTIA_CHECK(p->thread_count() == 0);
}

ASTIA_TEST(thread_at_rejects_vacant_and_out_of_range_slots) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    for (astia::u32 i = 0; i < observed_slots; ++i) {
        ASTIA_CHECK(!p->thread_at(i));
    }

    ASTIA_CHECK(!p->thread_at(observed_slots));
    ASTIA_CHECK(!p->thread_at(observed_slots + 1));

    auto value = make_thread(*p, 44);

    ASTIA_CHECK(p->add_thread(value));

    ASTIA_CHECK(p->thread_at(0));
    ASTIA_CHECK(!p->thread_at(observed_slots));

    ASTIA_CHECK(p->take_thread(value.get()).get() == value.get());
    ASTIA_CHECK(!p->thread_at(0));
}

ASTIA_TEST(thread_slots_survive_geometric_growth) {
    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    shptr<thread> values[9]{};

    for (astia::u32 i = 0; i < 9; ++i) {
        values[i] = make_thread(*p, 100 + i);

        ASTIA_CHECK(p->add_thread(values[i]));
        ASTIA_CHECK(values[i]->owner_slot() == i);
    }

    for (astia::u32 i = 0; i < 9; ++i) {
        ASTIA_CHECK(p->thread_at(i).get() == values[i].get());
    }

    for (auto& value : values) {
        ASTIA_CHECK(p->take_thread(value.get()).get() == value.get());
    }

    ASTIA_CHECK(p->thread_count() == 0);
}

ASTIA_TEST(thread_at_survives_concurrent_add_and_remove) {
    constexpr astia::u32 writer_count = 2;
    constexpr astia::u32 reader_count = 3;
    constexpr astia::u32 iterations   = 4000;

    alignas(process) static unsigned char storage[sizeof(process)];
    auto*                                 p = make_process(storage);

    std::atomic<bool>       start{false};
    std::atomic<bool>       stop{false};
    std::atomic<astia::u32> failures{0};

    auto writer = [&](astia::u32 base) {
        wait_for_start(start);

        for (astia::u32 i = 0; i < iterations; ++i) {
            auto value = make_thread(*p, base + i);

            if (!p->add_thread(value))
                ++failures;

            const auto removed = p->take_thread(value.get());

            if (removed.get() != value.get())
                ++failures;
        }
    };

    auto reader = [&] {
        wait_for_start(start);

        astia::u32 index = 0;

        while (!stop.load(std::memory_order_acquire)) {
            const auto value = p->thread_at(index % observed_slots);
            if (value) {
                if (value->owner() != p || value->tid() == 0)
                    ++failures;
            }

            if (p->thread_count() > observed_slots)
                ++failures;

            ++index;
        }
    };

    std::thread writers[writer_count];
    std::thread readers[reader_count];

    for (astia::u32 i = 0; i < writer_count; ++i) {
        writers[i] = std::thread(writer, 1 + i * 1000000);
    }

    for (auto& value : readers) {
        value = std::thread(reader);
    }

    start.store(true, std::memory_order_release);

    for (auto& value : writers) {
        value.join();
    }

    stop.store(true, std::memory_order_release);

    for (auto& value : readers) {
        value.join();
    }

    ASTIA_CHECK(failures.load(std::memory_order_acquire) == 0);
    ASTIA_CHECK(p->thread_count() == 0);

    for (astia::u32 i = 0; i < observed_slots; ++i) {
        ASTIA_CHECK(!p->thread_at(i));
    }
}

ASTIA_TEST(global_and_per_process_thread_limits_are_independent) {
    ASTIA_CHECK(astia::proc::register_process_limit_sysvars());

    const auto global_limit  = astia::sysvars::find("proc.max_threads");
    const auto process_limit = astia::sysvars::find("proc.max_threads_per_process");

    ASTIA_CHECK(global_limit);
    ASTIA_CHECK(process_limit);
    ASTIA_CHECK(astia::sysvars::store(global_limit.value, 4));
    ASTIA_CHECK(astia::sysvars::store(process_limit.value, 1));

    alignas(process) static unsigned char first_storage[sizeof(process)];
    alignas(process) static unsigned char second_storage[sizeof(process)];
    auto*                                 first  = make_process(first_storage);
    auto*                                 second = make_process(second_storage);

    auto first_value  = make_thread(*first, 500);
    auto second_value = make_thread(*second, 501);
    auto first_extra  = make_thread(*first, 502);

    ASTIA_CHECK(first->add_thread(first_value));
    ASTIA_CHECK(!first->add_thread(first_extra));
    ASTIA_CHECK(second->add_thread(second_value));

    ASTIA_CHECK(astia::sysvars::store(process_limit.value, 2));
    ASTIA_CHECK(first->add_thread(first_extra));

    auto second_extra = make_thread(*second, 503);

    ASTIA_CHECK(astia::sysvars::store(global_limit.value, 3));
    ASTIA_CHECK(!second->add_thread(second_extra));
    ASTIA_CHECK(astia::sysvars::store(global_limit.value, 4));
    ASTIA_CHECK(second->add_thread(second_extra));

    ASTIA_CHECK(first->take_thread(first_value.get()).get() == first_value.get());
    ASTIA_CHECK(first->take_thread(first_extra.get()).get() == first_extra.get());
    ASTIA_CHECK(second->take_thread(second_value.get()).get() == second_value.get());
    ASTIA_CHECK(second->take_thread(second_extra.get()).get() == second_extra.get());

    ASTIA_CHECK(astia::sysvars::store(global_limit.value, 4096));
    ASTIA_CHECK(astia::sysvars::store(process_limit.value, 256));
}
