#include <astia/core/resume_queue.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/strings.hpp>

#include "core/init_internal.hpp"
#include "test.hpp"

#include <coroutine>

namespace {
    char       captured[4096];
    astia::usz captured_size = 0;
    astia::u32 flush_count   = 0;

    void reset_capture() {
        captured_size = 0;
    }

    bool capture_contains(const char* needle) {
        const auto wanted = astia::string_view::from_c_str(needle);

        if (wanted.size == 0)
            return true;

        for (astia::usz i = 0; i + wanted.size <= captured_size; ++i) {
            bool matches = true;

            for (astia::usz j = 0; j < wanted.size; ++j) {
                if (captured[i + j] != wanted.data[j]) {
                    matches = false;

                    break;
                }
            }

            if (matches)
                return true;
        }

        return false;
    }
} // namespace

namespace astia::log::detail {
    void emit(level, const char* data, u32 length) {
        for (u32 i = 0; i < length && captured_size < sizeof(captured); ++i) {
            captured[captured_size++] = data[i];
        }
    }

    void prefix(record_builder& record, level, const char* context, u32 length) {
        record.append(context, length);
        record.append(": ", 2);
    }
} // namespace astia::log::detail

namespace astia::log {
    void flush() {
        ++flush_count;
    }
} // namespace astia::log

namespace {
    bool run_step(astia::core::task<void> step) {
        step.resume();

        return step.done() && !step.failed();
    }
} // namespace

ASTIA_TEST(resume_queue_allocation_failure_fails_core_step) {
    astia::core::detail::reset_resume_queues_for_test();

    astia::init::context ctx{};

    reset_capture();

    flush_count = 0;

    astia_test::fail_next_allocation();

    ASTIA_CHECK(!run_step(astia::core::step_core(ctx)));
    ASTIA_CHECK(flush_count == 1);
    ASTIA_CHECK(capture_contains("core: resume queues: allocation failed"));

    auto fake = std::coroutine_handle<>::from_address(reinterpret_cast<void*>(0x1));

    ASTIA_CHECK(!astia::core::schedule_resume(fake));

    ASTIA_CHECK(astia::core::initialize_resume_queues() == astia::core::init_error::none);
    ASTIA_CHECK(run_step(astia::core::step_core(ctx)));
}

ASTIA_TEST(resume_queue_normal_boot_is_unchanged) {
    astia::core::detail::reset_resume_queues_for_test();

    astia::init::context ctx{};

    reset_capture();

    flush_count = 0;

    ASTIA_CHECK(run_step(astia::core::step_core(ctx)));
    ASTIA_CHECK(run_step(astia::core::step_core(ctx)));
    ASTIA_CHECK(flush_count == 0);
    ASTIA_CHECK(captured_size == 0);
}

namespace {
    struct dedup_probe_state {
        std::coroutine_handle<> handle{};
        int                     resumed     = 0;
        bool                    rescheduled = false;
    };

    struct dedup_probe {
        struct promise_type {
            dedup_probe get_return_object() {
                return {std::coroutine_handle<promise_type>::from_promise(*this)};
            }

            std::suspend_always initial_suspend() {
                return {};
            }

            std::suspend_always final_suspend() noexcept {
                return {};
            }

            void return_void() {}

            void unhandled_exception() {}
        };

        std::coroutine_handle<promise_type> handle;
    };

    struct capture_handle {
        dedup_probe_state& state;

        bool await_ready() const {
            return false;
        }

        bool await_suspend(std::coroutine_handle<> value) {
            state.handle = value;

            return false; // do not suspend: only capture the handle
        }

        void await_resume() const {}
    };

    /// First resume runs while its own slot is RUNNING and asks for the same
    /// continuation and generation again - the shape a re-parked wait has,
    /// because a fresh completion restarts its generation at 1.
    dedup_probe dedup_probe_body(dedup_probe_state& state) {
        co_await capture_handle{state};

        ++state.resumed;

        if (state.resumed == 1) {
            state.rescheduled = astia::core::schedule_resume(state.handle, 1);

            co_await std::suspend_always{};

            ++state.resumed; // only a second resume reaches here
        }
    }
} // namespace

ASTIA_TEST(resume_queue_running_slot_does_not_drop_the_new_resume) {
    astia::core::detail::reset_resume_queues_for_test();

    ASTIA_CHECK(astia::core::initialize_resume_queues() == astia::core::init_error::none);

    dedup_probe_state state;
    dedup_probe       probe = dedup_probe_body(state);

    ASTIA_CHECK(astia::core::schedule_resume(probe.handle, 1));

    // The probe runs with its slot RUNNING and re-schedules itself.
    (void) astia::core::drain_resumes();
    (void) astia::core::drain_resumes();

    // A correct dedup only matches queued slots, so the second resume runs.
    ASTIA_CHECK(state.rescheduled);
    ASTIA_CHECK(state.resumed == 2);

    probe.handle.destroy();
}
