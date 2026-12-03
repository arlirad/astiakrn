// Offline migration of parked resume continuations.  The queue is per-CPU by
// construction, so these tests model producers and drainers on distinct
// logical CPUs through the host current-CPU hook.

#include <astia/core/resume_queue.hpp>
#include <astia/resource_limits.hpp>

#include "host_cpu.hpp"
#include "support/test.hpp"

#include <atomic>
#include <coroutine>
#include <thread>
#include <vector>

namespace {
    using astia::u32;
    using astia::u64;

    struct resume_log {
        int order[512]{};
        u32 count = 0;
    };

    struct logging_coroutine {
        struct promise_type {
            logging_coroutine get_return_object() {
                return logging_coroutine{
                    std::coroutine_handle<promise_type>::from_promise(*this)};
            }

            std::suspend_never initial_suspend() noexcept {
                return {};
            }

            std::suspend_always final_suspend() noexcept {
                return {};
            }

            void return_void() {}

            void unhandled_exception() {}
        };

        using handle_type = std::coroutine_handle<promise_type>;

        static logging_coroutine start(resume_log& log, int id) {
            co_await std::suspend_always{};

            log.order[log.count++] = id;
        }

        explicit logging_coroutine(handle_type value) : handle(value) {}

        logging_coroutine(const logging_coroutine&)            = delete;
        logging_coroutine& operator=(const logging_coroutine&) = delete;

        logging_coroutine(logging_coroutine&& other) noexcept : handle(other.handle) {
            other.handle = {};
        }

        logging_coroutine& operator=(logging_coroutine&& other) noexcept {
            if (this != &other) {
                reset();

                handle       = other.handle;
                other.handle = {};
            }

            return *this;
        }

        ~logging_coroutine() {
            reset();
        }

        void reset() {
            if (handle) {
                handle.destroy();

                handle = {};
            }
        }

        handle_type handle{};
    };

    struct rig {
        resume_log                     log;
        std::vector<logging_coroutine> coroutines;

        void initialize(u32 cpus) {
            astia::core::detail::reset_resume_queues_for_test();
            astia::arch::test::set_online_cpu_count(cpus);
            astia::arch::test::set_current_cpu(0);

            ASTIA_CHECK(astia::core::initialize_resume_queues() ==
                        astia::core::init_error::none);
        }

        void create(int count) {
            for (int i = 0; i < count; ++i) {
                coroutines.push_back(logging_coroutine::start(log, i));
            }
        }

        void park(u32 cpu, int count) {
            const astia::usz base = coroutines.size();

            create(count);
            astia::arch::test::set_current_cpu(cpu);

            for (int i = 0; i < count; ++i) {
                ASTIA_CHECK(astia::core::schedule_resume(
                    coroutines[base + static_cast<astia::usz>(i)].handle,
                    static_cast<u64>(i) + 1));
            }
        }

        void expect_exactly_once(int count, int skipped = -1) const {
            bool seen[512]{};

            for (u32 i = 0; i < log.count; ++i) {
                const int id = log.order[i];

                ASTIA_CHECK(id >= 0 && id < count);
                ASTIA_CHECK(!seen[id]);

                seen[id] = true;
            }

            for (int id = 0; id < count; ++id) {
                ASTIA_CHECK(seen[id] == (id != skipped));
            }
        }
    };
} // namespace

ASTIA_TEST(parked_resumes_migrate_to_a_live_cpu_in_order) {
    rig test;

    test.initialize(4);
    test.park(2, 40);

    astia::arch::test::set_current_cpu(0);

    ASTIA_CHECK(astia::core::drain_resumes() == 0);
    ASTIA_CHECK(test.log.count == 0);

    ASTIA_CHECK(astia::core::resume_queue_offline(2, 0));
    ASTIA_CHECK(astia::core::drain_resumes() == 40);
    ASTIA_CHECK(test.log.count == 40);

    for (u32 i = 0; i < test.log.count; ++i) {
        ASTIA_CHECK(test.log.order[i] == static_cast<int>(i));
    }

    ASTIA_CHECK(astia::core::drain_resumes() == 0);

    astia::core::resume_queue_online(2);
    astia::arch::test::set_current_cpu(2);

    test.coroutines.push_back(logging_coroutine::start(test.log, 99));

    ASTIA_CHECK(astia::core::schedule_resume(test.coroutines.back().handle, 99));
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(test.log.count == 41);
    ASTIA_CHECK(test.log.order[40] == 99);
}

ASTIA_TEST(offline_with_an_empty_resume_queue_is_a_no_op) {
    rig test;

    test.initialize(2);

    astia::arch::test::set_current_cpu(1);
    ASTIA_CHECK(astia::core::resume_queue_offline(1, 0));
    ASTIA_CHECK(astia::core::drain_resumes() == 0);

    astia::arch::test::set_current_cpu(0);
    ASTIA_CHECK(astia::core::drain_resumes() == 0);

    astia::core::resume_queue_online(1);
    test.park(1, 1);
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(test.log.count == 1);
}

ASTIA_TEST(offline_online_churn_resumes_each_entry_exactly_once) {
    rig test;

    test.initialize(2);

    for (u32 round = 0; round < 200; ++round) {
        const u32 source = round % 2;
        const u32 target = 1 - source;

        test.log = {};

        astia::arch::test::set_current_cpu(source);
        test.park(source, 4);

        ASTIA_CHECK(astia::core::resume_queue_offline(source, target));

        astia::arch::test::set_current_cpu(target);
        ASTIA_CHECK(astia::core::drain_resumes() == 4);
        ASTIA_CHECK(test.log.count == 4);

        for (u32 i = 0; i < test.log.count; ++i) {
            ASTIA_CHECK(test.log.order[i] == static_cast<int>(i));
        }

        astia::core::resume_queue_online(source);
        astia::arch::test::set_current_cpu(source);
        ASTIA_CHECK(astia::core::drain_resumes() == 0);

        test.coroutines.clear();
    }
}

ASTIA_TEST(cancel_before_offline_is_not_resumed) {
    rig test;

    test.initialize(2);
    test.park(0, 20);

    astia::arch::test::set_current_cpu(0);
    astia::core::cancel_resume(test.coroutines[7].handle, 8);

    astia::arch::test::set_current_cpu(1);
    ASTIA_CHECK(astia::core::resume_queue_offline(0, 1));
    ASTIA_CHECK(astia::core::drain_resumes() == 19);

    test.expect_exactly_once(20, 7);
}

ASTIA_TEST(concurrent_park_and_offline_never_loses_or_duplicates) {
    constexpr u32 count = 200;

    rig test;

    test.initialize(2);
    test.create(count);

    std::atomic<bool> start{false};
    std::atomic<u32>  accepted{0};

    std::thread producer([&] {
        astia::arch::test::set_current_cpu(0);

        while (!start.load(std::memory_order_acquire)) {
        }

        for (u32 i = 0; i < count; ++i) {
            if (astia::core::schedule_resume(test.coroutines[i].handle,
                                             static_cast<u64>(i) + 1))
                accepted.fetch_add(1, std::memory_order_relaxed);
        }
    });

    bool offlined = false;

    std::thread offliner([&] {
        astia::arch::test::set_current_cpu(1);

        while (!start.load(std::memory_order_acquire)) {
        }

        offlined = astia::core::resume_queue_offline(0, 1);
    });

    start.store(true, std::memory_order_release);

    producer.join();
    offliner.join();

    ASTIA_CHECK(offlined);
    ASTIA_CHECK(accepted.load() == count);
    ASTIA_CHECK(test.log.count == 0);

    astia::arch::test::set_current_cpu(1);
    ASTIA_CHECK(astia::core::drain_resumes(count) == count);

    test.expect_exactly_once(static_cast<int>(count));

    test.coroutines.push_back(logging_coroutine::start(test.log, 999));

    astia::arch::test::set_current_cpu(0);
    ASTIA_CHECK(astia::core::schedule_resume(test.coroutines.back().handle, 999));

    astia::arch::test::set_current_cpu(1);
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(astia::core::drain_resumes() == 0);
}

ASTIA_TEST(cancel_racing_offline_never_resumes_the_canceled_entry) {
    constexpr u32 count = 32;

    rig test;

    test.initialize(2);
    test.park(0, count);

    std::atomic<bool> start{false};

    std::thread canceller([&] {
        astia::arch::test::set_current_cpu(0);

        while (!start.load(std::memory_order_acquire)) {
        }

        astia::core::cancel_resume(test.coroutines[3].handle, 4);
    });

    std::thread offliner([&] {
        astia::arch::test::set_current_cpu(1);

        while (!start.load(std::memory_order_acquire)) {
        }

        astia::core::resume_queue_offline(0, 1);
    });

    start.store(true, std::memory_order_release);

    canceller.join();
    offliner.join();

    astia::arch::test::set_current_cpu(1);
    ASTIA_CHECK(astia::core::drain_resumes() == count - 1);

    test.expect_exactly_once(static_cast<int>(count), 3);
}

ASTIA_TEST(negative_control_a_parked_entry_is_invisible_to_other_cpus) {
    rig test;

    test.initialize(2);
    test.park(1, 1);

    // Without the offline hook this is the whole story: the owner's queue has
    // no drain point on a surviving CPU, so the entry stays parked forever.
    astia::arch::test::set_current_cpu(0);
    ASTIA_CHECK(astia::core::drain_resumes() == 0);
    ASTIA_CHECK(test.log.count == 0);

    // The hook is what makes the same entry reachable exactly once.
    ASTIA_CHECK(astia::core::resume_queue_offline(1, 0));
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(test.log.count == 1 && test.log.order[0] == 0);
}
