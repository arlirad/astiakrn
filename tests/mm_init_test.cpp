#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/strings.hpp>

#include "arena.hpp"
#include "init_internal.hpp"
#include "test.hpp"

namespace {
    using astia::mm::frame_allocator;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    char       captured[4096];
    astia::usz captured_size = 0;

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

    astia::init::context context_for(astia::boot::boot_info& info) {
        astia::init::context ctx{};

        ctx.info = &info;

        return ctx;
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
    void flush() {}
} // namespace astia::log

namespace {
    bool run_step(astia::core::task<void> step) {
        step.resume();

        return step.done() && !step.failed();
    }
} // namespace

ASTIA_TEST(frames_step_fails_with_allocator_reason_on_empty_map) {
    astia::boot::boot_info info{};

    auto ctx = context_for(info);

    reset_capture();

    ASTIA_CHECK(!run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(!astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(capture_contains("frame allocator"));
    ASTIA_CHECK(capture_contains("no usable memory"));
    ASTIA_CHECK(capture_contains("range=[0,0)"));
}

ASTIA_TEST(frames_step_fails_when_no_span_holds_the_bitmap) {
    astia::boot::boot_info info{};

    // A single frame at the top of the physical range makes the bitmap for
    // the whole extent far larger than the only span that could hold it.
    info.memory.add(0xffffffffffffe000ull, frame_allocator::frame_size,
                    memory_type::usable);

    auto ctx = context_for(info);

    reset_capture();

    ASTIA_CHECK(!run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(!astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(capture_contains("frame allocator"));
    ASTIA_CHECK(capture_contains("no span can hold the bitmap"));
    ASTIA_CHECK(capture_contains("bitmap="));
}

ASTIA_TEST(frames_step_boots_with_usable_memory) {
    astia_test::map_arena();

    astia::boot::boot_info info{};

    info.memory.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);

    auto ctx = context_for(info);

    reset_capture();

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() > 0);
    ASTIA_CHECK(!capture_contains("dropped"));
}

ASTIA_TEST(frames_step_reports_dropped_regions_and_boots) {
    astia_test::map_arena();

    astia::boot::boot_info info{};

    info.memory.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    info.memory.add(astia_test::arena_end + frame_allocator::frame_size + 0x100, 0x100,
                    memory_type::usable);

    auto ctx = context_for(info);

    reset_capture();

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() > 0);
    ASTIA_CHECK(capture_contains("dropped 1 usable region"));
}
