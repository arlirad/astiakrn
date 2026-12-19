// Host concurrency test for the ppc64 context pool.
//
// The pool used to claim slots with a plain `if (!used) { used = true; }`,
// so two spawns could be handed the same context and overwrite each other's
// continuation.  The workers below claim, stamp and release slots in a loop
// while a shared live set records every pointer; a duplicate claim or a
// canary that changes while its owner still holds the slot is a failure.
// The token tests cover the two other ownership holes: a second destroy of
// one claim (concurrent or not) and a stale pointer after the slot has been
// handed out again.  Build this target with -fsanitize=thread to also catch
// unsynchronized access to the slot payload.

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
                const auto claim = pool.create();

                // Eight workers share eight slots: exhaustion is expected
                // transiently and is not a failure.
                if (claim.value == nullptr) {
                    std::this_thread::yield();
                    continue;
                }

                if (claim.token == 0)
                    (void) failures.fetch_add(1, memory_order::relaxed);

                {
                    std::lock_guard<std::mutex> guard(live.mutex);

                    if (!live.values.insert(claim.value).second)
                        (void) failures.fetch_add(1, memory_order::relaxed);
                }

                const u64 generation = claim.value->generation;
                const u64 stamp      = (u64{worker} << 32) ^ round ^ 0x51515151u;

                claim.value->registers[0]  = stamp;
                claim.value->registers[21] = ~stamp;

                std::this_thread::yield();

                if (claim.value->generation != generation ||
                    claim.value->magic != arch::context::live_magic ||
                    claim.value->registers[0] != stamp ||
                    claim.value->registers[21] != ~stamp)
                    (void) failures.fetch_add(1, memory_order::relaxed);

                {
                    std::lock_guard<std::mutex> guard(live.mutex);

                    if (live.values.erase(claim.value) != 1)
                        (void) failures.fetch_add(1, memory_order::relaxed);
                }

                if (!pool.destroy(claim.value, claim.token))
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

    const auto claim = pool.create();

    ASTIA_CHECK(claim.value != nullptr);
    ASTIA_CHECK(claim.token != 0);
    ASTIA_CHECK(claim.value->used);
    ASTIA_CHECK(claim.value->magic == arch::context::live_magic);

    ASTIA_CHECK(pool.destroy(claim.value, claim.token));
    ASTIA_CHECK(!pool.destroy(claim.value, claim.token));
    ASTIA_CHECK(!claim.value->used);
    ASTIA_CHECK(claim.value->magic == 0);
}

ASTIA_TEST(ppc64_context_pool_rejects_a_stale_token_after_reuse) {
    arch::ppc64::context_pool<arch::context, 2> pool;

    const auto first = pool.create();

    ASTIA_CHECK(first.value != nullptr);
    ASTIA_CHECK(pool.destroy(first.value, first.token));

    const auto second = pool.create();

    ASTIA_CHECK(second.value == first.value); // the slot is recycled
    ASTIA_CHECK(second.token != first.token);

    // The old owner's pointer and token must not release the new claim.
    ASTIA_CHECK(!pool.destroy(first.value, first.token));
    ASTIA_CHECK(second.value->used);
    ASTIA_CHECK(second.value->magic == arch::context::live_magic);

    ASTIA_CHECK(pool.destroy(second.value, second.token));
}

ASTIA_TEST(ppc64_context_pool_lets_only_one_racing_destroy_win) {
    arch::ppc64::context_pool<arch::context, 2> pool;

    const auto claim = pool.create();

    ASTIA_CHECK(claim.value != nullptr);

    astia::atomic<u32> wins{0};
    astia::atomic<u32> ready{0};

    auto racer = [&] {
        (void) ready.fetch_add(1, memory_order::release);

        while (ready.load(memory_order::acquire) != 2) {
        }

        if (pool.destroy(claim.value, claim.token))
            (void) wins.fetch_add(1, memory_order::relaxed);
    };

    std::thread first(racer);
    std::thread second(racer);

    first.join();
    second.join();

    ASTIA_CHECK(wins.load(memory_order::acquire) == 1);
}

ASTIA_TEST(ppc64_context_pool_reports_exhaustion) {
    arch::ppc64::context_pool<arch::context, 2> pool;

    const auto first  = pool.create();
    const auto second = pool.create();

    ASTIA_CHECK(first.value != nullptr);
    ASTIA_CHECK(second.value != nullptr);
    ASTIA_CHECK(first.value != second.value);
    ASTIA_CHECK(pool.create().value == nullptr);
    ASTIA_CHECK(pool.live_count() == 2);

    ASTIA_CHECK(pool.destroy(first.value, first.token));
    ASTIA_CHECK(pool.create().value != nullptr);
}
