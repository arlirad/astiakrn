#include <astia/log.hpp>
#include <astia/shutdown.hpp>

#include "support/test.hpp"
#include <condition_variable>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace astia::log::detail {
    void emit(level, const char*, astia::u32) {}

    void prefix(record_builder&, level, const char*, astia::u32) {}
} // namespace astia::log::detail

namespace {
    using astia::shutdown::handler;
    using astia::shutdown::detail::dispatch_executor;

    constexpr astia::usz fake_capacity = 8;
    constexpr int        call_capacity = 16;

    /// One executor task: the handler runs on its own thread, exactly like the
    /// kernel executor, and the dispatcher only observes `status`.
    struct fake_task {
        std::thread       worker;
        std::atomic<int>  status{-1}; // -1 running, 0 failed, 1 succeeded
        std::atomic<bool> entered{false};
    };

    struct marker {
        int                id;
        bool               result;
        bool               blocks   = false;
        std::atomic<bool>* observes = nullptr;
        std::atomic<bool>  observed{false};
        std::atomic<bool>  finished{false};
    };

    std::atomic<int> calls[call_capacity]{};
    std::atomic<int> call_count{0};

    /// Gate shared by every blocking handler. A handler announces itself and
    /// waits; the test (or its helper thread) opens the gate to release it.
    std::mutex              gate_mutex;
    std::condition_variable gate_cv;
    bool                    gate_entered = false;
    bool                    gate_open    = false;

    int  observed_calls_before_release = -1;
    bool released_after_entry          = false;

    fake_task  tasks[fake_capacity]{};
    astia::usz task_count      = 0;
    astia::usz starts          = 0;
    astia::usz abandons        = 0;
    astia::usz relaxes         = 0;
    astia::u64 clock           = 0;
    astia::u64 clock_step      = astia::shutdown::handler_timeout_ns;
    astia::u64 clock_stride    = 1024;
    astia::u64 clock_polls     = 0;
    bool       block_next      = false;
    bool       clock_available = true;

    thread_local fake_task* active_task = nullptr;

    void record_call(int id) {
        calls[call_count.fetch_add(1)].store(id);
    }

    void wait_for_gate() {
        std::unique_lock<std::mutex> lock(gate_mutex);

        gate_entered = true;

        if (active_task != nullptr)
            active_task->entered.store(true);

        gate_cv.notify_all();
        gate_cv.wait(lock, [] { return gate_open; });
    }

    void release_gate() {
        {
            const std::lock_guard<std::mutex> lock(gate_mutex);

            gate_open = true;
        }

        gate_cv.notify_all();
    }

    /// Release the first blocked handler once it has entered. Bounded by a real
    /// timeout so a broken dispatch fails the test instead of hanging it.
    bool release_after_entry() {
        std::unique_lock<std::mutex> lock(gate_mutex);

        const bool entered =
            gate_cv.wait_for(lock, std::chrono::seconds(10), [] { return gate_entered; });

        observed_calls_before_release = call_count.load();
        gate_open                     = true;

        lock.unlock();
        gate_cv.notify_all();

        return entered;
    }

    void join_tasks() {
        release_gate();

        for (astia::usz i = 0; i < task_count; ++i) {
            if (tasks[i].worker.joinable())
                tasks[i].worker.join();
        }
    }

    /// Joins every executor thread before the test's handlers go out of scope.
    struct task_joiner {
        ~task_joiner() {
            join_tasks();
        }
    };

    bool mark(void* context) {
        auto* value = static_cast<marker*>(context);

        record_call(value->id);

        if (value->observes != nullptr)
            value->observed.store(value->observes->load());

        if (value->blocks)
            wait_for_gate();

        value->finished.store(true);

        return value->result;
    }

    bool fake_start(handler fn, void* context, void** task) {
        if (fn == nullptr || task == nullptr || task_count == fake_capacity)
            return false;

        fake_task& value = tasks[task_count];

        const bool blocked = block_next;

        value.status.store(-1);
        value.entered.store(false);

        value.worker = std::thread([fn, context, blocked, &value] {
            active_task = &value;

            if (blocked)
                wait_for_gate();

            const bool ok = fn(context);

            {
                const std::lock_guard<std::mutex> lock(gate_mutex);

                value.status.store(ok ? 1 : 0);
            }

            gate_cv.notify_all();
        });

        // Wait until the handler either finished or parked at the gate. The
        // poll budget is otherwise decided by thread-scheduling luck.
        {
            std::unique_lock<std::mutex> lock(gate_mutex);

            gate_cv.wait(lock, [&value] {
                return value.status.load() != -1 || value.entered.load();
            });
        }

        block_next = false;
        *task      = &value;

        ++task_count;
        ++starts;

        return true;
    }

    int fake_poll(void* task) {
        const int status = static_cast<fake_task*>(task)->status.load();
        if (status == 1)
            return 1;

        return status == 0 ? 2 : 0;
    }

    void fake_abandon(void*) {
        ++abandons;
    }

    void fake_relax() {
        ++relaxes;

        if (clock_available) {
            ++clock_polls;

            if (clock_polls >= clock_stride) {
                clock_polls = 0;
                clock += clock_step;
            }
        }

        std::this_thread::yield();
    }

    astia::u64 fake_now_ns() {
        return clock_available ? clock : 0;
    }

    const dispatch_executor fake_backend{
        fake_start, fake_poll, fake_abandon, fake_relax, fake_now_ns,
    };

    void reset_fake() {
        join_tasks();

        {
            const std::lock_guard<std::mutex> lock(gate_mutex);

            gate_entered = false;
            gate_open    = false;
        }

        for (astia::usz i = 0; i < task_count; ++i) {
            tasks[i].status.store(-1);
            tasks[i].entered.store(false);
        }

        task_count                    = 0;
        starts                        = 0;
        abandons                      = 0;
        relaxes                       = 0;
        clock                         = 0;
        clock_step                    = astia::shutdown::handler_timeout_ns;
        clock_stride                  = 1024;
        clock_polls                   = 0;
        block_next                    = false;
        clock_available               = true;
        observed_calls_before_release = -1;
        released_after_entry          = false;

        call_count.store(0);

        for (std::atomic<int>& call : calls) {
            call.store(0);
        }
    }

    bool register_marker(astia::shutdown::tier level, const char* name, marker& value) {
        return astia::shutdown::register_handler(level, name, mark, &value);
    }

    struct reentrant_state {
        bool nested_result = true;
        int  nested_calls  = 0;
    };

    bool reentrant_handler(void* context) {
        auto* value = static_cast<reentrant_state*>(context);

        record_call(10);

        value->nested_result = astia::shutdown::initiate();
        value->nested_calls  = call_count.load();

        record_call(11);

        return true;
    }
} // namespace

ASTIA_TEST(shutdown_watchdog_abandons_blocking_handler_and_runs_final) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    block_next = true;

    marker      blocking{1, true};
    marker      flush{2, true};
    marker      platform{3, true};
    marker      final{4, true};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "blocking", blocking));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::flush, "flush", flush));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(abandons == 1);
    ASTIA_CHECK(starts == 3);
    ASTIA_CHECK(call_count == 3);
    ASTIA_CHECK(calls[0] == 2);
    ASTIA_CHECK(calls[1] == 3);
    ASTIA_CHECK(calls[2] == 4);
    ASTIA_CHECK(!astia::shutdown::initiate());
}

ASTIA_TEST(shutdown_executor_reports_handler_failure) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    marker      failing{1, false};
    marker      platform{2, true};
    marker      final{3, true};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "failing", failing));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(abandons == 0);
    ASTIA_CHECK(starts == 2);
    ASTIA_CHECK(call_count == 3);
    ASTIA_CHECK(calls[0] == 1);
    ASTIA_CHECK(calls[1] == 2);
    ASTIA_CHECK(calls[2] == 3);
}

ASTIA_TEST(shutdown_watchdog_backstops_a_missing_clock) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    block_next      = true;
    clock_available = false;

    marker      blocking{1, true};
    marker      platform{2, true};
    marker      final{3, true};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "blocking", blocking));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(abandons == 1);
    ASTIA_CHECK(relaxes == astia::shutdown::handler_max_polls);
    ASTIA_CHECK(call_count == 2);
    ASTIA_CHECK(calls[0] == 2);
    ASTIA_CHECK(calls[1] == 3);
}

ASTIA_TEST(shutdown_final_override_is_not_dispatched_through_executor) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    marker      platform{1, true};
    marker      override_final{2, true};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));

    ASTIA_CHECK(astia::shutdown::initiate(mark, &override_final));
    ASTIA_CHECK(starts == 1);
    ASTIA_CHECK(abandons == 0);
    ASTIA_CHECK(call_count == 2);
    ASTIA_CHECK(calls[0] == 1);
    ASTIA_CHECK(calls[1] == 2);
}

ASTIA_TEST(shutdown_executor_rejects_incomplete_table) {
    astia::shutdown::detail::reset_for_test();

    dispatch_executor incomplete{};

    ASTIA_CHECK(!astia::shutdown::detail::set_dispatch_executor(&incomplete));
    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(nullptr));
}

ASTIA_TEST(shutdown_waits_for_blocking_handler_then_runs_later_tiers) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    // The timeout is far away: the blocking handler is supposed to finish, so
    // only the poll budget may bound it.
    clock_step = 1;

    marker      blocking{1, true, true};
    marker      flush{2, true};
    marker      platform{3, true};
    marker      final{4, true};
    task_joiner joiner;

    flush.observes = &blocking.finished;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "blocking", blocking));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::flush, "flush", flush));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    std::thread releaser{[] { released_after_entry = release_after_entry(); }};

    ASTIA_CHECK(astia::shutdown::initiate());

    releaser.join();

    ASTIA_CHECK(released_after_entry);
    ASTIA_CHECK(observed_calls_before_release == 1);
    ASTIA_CHECK(blocking.finished.load());
    ASTIA_CHECK(flush.observed.load());
    ASTIA_CHECK(abandons == 0);
    ASTIA_CHECK(call_count == 4);
    ASTIA_CHECK(calls[0] == 1);
    ASTIA_CHECK(calls[1] == 2);
    ASTIA_CHECK(calls[2] == 3);
    ASTIA_CHECK(calls[3] == 4);
}

ASTIA_TEST(shutdown_abandons_handler_that_never_finishes_and_still_runs_final) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    marker      stuck{1, true, true};
    marker      flush{2, true};
    marker      platform{3, true};
    marker      final{4, true};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "stuck", stuck));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::flush, "flush", flush));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    // The dispatch is bounded by the handler clock, so this returns without the
    // stuck handler ever finishing.
    ASTIA_CHECK(!astia::shutdown::initiate());
    ASTIA_CHECK(abandons == 1);
    ASTIA_CHECK(relaxes < astia::shutdown::handler_max_polls);
    ASTIA_CHECK(!stuck.finished.load());
    ASTIA_CHECK(call_count == 4);
    ASTIA_CHECK(calls[0] == 1);
    ASTIA_CHECK(calls[1] == 2);
    ASTIA_CHECK(calls[2] == 3);
    ASTIA_CHECK(calls[3] == 4);

    // Release the abandoned task and observe that it only now completes: the
    // watchdog gave up on a handler that was still running.
    release_gate();
    join_tasks();

    ASTIA_CHECK(stuck.finished.load());
}

ASTIA_TEST(shutdown_final_override_failure_is_reported_after_platform) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    marker      prepare{1, true};
    marker      platform{2, true};
    marker      override_final{3, false};
    task_joiner joiner;

    ASTIA_CHECK(register_marker(astia::shutdown::tier::prepare, "prepare", prepare));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));

    ASTIA_CHECK(!astia::shutdown::initiate(mark, &override_final));
    ASTIA_CHECK(abandons == 0);
    ASTIA_CHECK(starts == 2);
    ASTIA_CHECK(call_count == 3);
    ASTIA_CHECK(calls[0] == 1);
    ASTIA_CHECK(calls[1] == 2);
    ASTIA_CHECK(calls[2] == 3);
}

ASTIA_TEST(shutdown_reentrant_initiate_is_rejected) {
    astia::shutdown::detail::reset_for_test();
    reset_fake();

    ASTIA_CHECK(astia::shutdown::detail::set_dispatch_executor(&fake_backend));

    reentrant_state state;
    marker          platform{2, true};
    marker          final{3, true};
    task_joiner     joiner;

    ASTIA_CHECK(astia::shutdown::register_handler(
        astia::shutdown::tier::prepare, "reentrant", reentrant_handler, &state));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::platform, "platform", platform));
    ASTIA_CHECK(register_marker(astia::shutdown::tier::final, "final", final));

    ASTIA_CHECK(astia::shutdown::initiate());
    ASTIA_CHECK(!state.nested_result);
    ASTIA_CHECK(state.nested_calls == 1);
    ASTIA_CHECK(call_count == 4);
    ASTIA_CHECK(calls[0] == 10);
    ASTIA_CHECK(calls[1] == 11);
    ASTIA_CHECK(calls[2] == 2);
    ASTIA_CHECK(calls[3] == 3);

    ASTIA_CHECK(!astia::shutdown::initiate());
}
