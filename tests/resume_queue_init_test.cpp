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
