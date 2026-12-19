// Host concurrency test for the ppc64 context pool.
//
// The pool used to claim slots with a plain `if (!used) { used = true; }`,
// so two spawns could be handed the same context and overwrite each other's
// continuation.  The workers below claim, stamp and release slots in a loop
// while a shared live set records every pointer; a duplicate claim or a
// canary that changes while its owner still holds the slot is a failure.
// Build this target with -fsanitize=thread to also catch unsynchronized
// access to the slot payload.

#include "context.hpp"
#include "context_pool.hpp"
#include "support/test.hpp"

#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace {
    using namespace astia;

    constexpr u32 pool_capacity = 8;
    constexpr u32 worker_count  = 8;
    constexpr u32 rounds        = 2000;

    struct live_set {
        std::mutex               mutex;
        std::set<arch::context*> values;
    };
} // namespace

ASTIA_TEST(ppc64_context_pool_never_hands_out_a_live_slot_twice) {
    arch::ppc64::context_pool<arch::context, pool_capacity> pool;
    live_set                                                live;
    astia::atomic<u32>                                      failures{0};

    std::vector<std::thread> workers;

    for (u32 worker = 0; worker < worker_count; ++worker) {
        workers.emplace_back([&, worker] {
            u32 round = 0;

            while (round < rounds) {
                arch::context* value = pool.create();

                // Eight workers share eight slots: exhaustion is expected
                // transiently and is not a failure.
                if (value == nullptr) {
                    std::this_thread::yield();
                    continue;
                }

                {
                    std::lock_guard<std::mutex> guard(live.mutex);

                    if (!live.values.insert(value).second)
                        (void) failures.fetch_add(1, memory_order::relaxed);
                }

                const u64 generation = value->generation;
                const u64 stamp      = (u64{worker} << 32) ^ round ^ 0x51515151u;

                value->registers[0]  = stamp;
                value->registers[21] = ~stamp;

                std::this_thread::yield();

                if (value->generation != generation ||
                    value->magic != arch::context::live_magic ||
                    value->registers[0] != stamp || value->registers[21] != ~stamp)
                    (void) failures.fetch_add(1, memory_order::relaxed);

                {
                    std::lock_guard<std::mutex> guard(live.mutex);

                    if (live.values.erase(value) != 1)
                        (void) failures.fetch_add(1, memory_order::relaxed);
                }

                if (!pool.destroy(value))
                    (void) failures.fetch_add(1, memory_order::relaxed);

                ++round;
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    ASTIA_CHECK(failures.load(memory_order::acquire) == 0);
    ASTIA_CHECK(pool.live_count() == 0);
}

ASTIA_TEST(ppc64_context_pool_rejects_a_second_destroy) {
    arch::ppc64::context_pool<arch::context, 2> pool;

    arch::context* value = pool.create();
    ASTIA_CHECK(value != nullptr);
    ASTIA_CHECK(value->used);
    ASTIA_CHECK(value->magic == arch::context::live_magic);

    ASTIA_CHECK(pool.destroy(value));
    ASTIA_CHECK(!pool.destroy(value));
    ASTIA_CHECK(!value->used);
    ASTIA_CHECK(value->magic == 0);
}

ASTIA_TEST(ppc64_context_pool_reports_exhaustion) {
    arch::ppc64::context_pool<arch::context, 2> pool;

    arch::context* first  = pool.create();
    arch::context* second = pool.create();

    ASTIA_CHECK(first != nullptr);
    ASTIA_CHECK(second != nullptr);
    ASTIA_CHECK(first != second);
    ASTIA_CHECK(pool.create() == nullptr);
    ASTIA_CHECK(pool.live_count() == 2);

    ASTIA_CHECK(pool.destroy(first));
    ASTIA_CHECK(pool.create() != nullptr);
}
