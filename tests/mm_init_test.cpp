#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/strings.hpp>

#include "arena.hpp"
#include "init_internal.hpp"
#include "test.hpp"

namespace {
    using astia::mm::allocator;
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

    void context_for(astia::init::context& ctx, astia::boot::boot_info& info) {
        ctx.info = &info;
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

    astia::init::context ctx{};

    context_for(ctx, info);

    reset_capture();

    ASTIA_CHECK(!run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(!astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(capture_contains("frame allocator"));
    ASTIA_CHECK(capture_contains("no usable memory"));
    ASTIA_CHECK(capture_contains("range=[0,0)"));
}

ASTIA_TEST(frames_step_fails_when_no_span_holds_the_metadata) {
    astia::boot::boot_info info{};

    // A single frame at the top of the physical range makes the metadata
    // for the whole extent far larger than the only span that could hold it.
    info.memory.add(0xffffffffffffe000ull, allocator::frame_size, memory_type::usable);

    astia::init::context ctx{};

    context_for(ctx, info);

    reset_capture();

    ASTIA_CHECK(!run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(!astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(capture_contains("frame allocator"));
    ASTIA_CHECK(capture_contains("no span can hold the metadata"));
    ASTIA_CHECK(capture_contains("metadata="));
}

ASTIA_TEST(frames_step_fails_on_wrapping_boot_range) {
    astia::boot::boot_info info{};

    info.initrd.paddr = 0xfffffffffffff000ull;
    info.initrd.size  = 0x2000;

    astia::init::context ctx{};

    context_for(ctx, info);

    reset_capture();

    ASTIA_CHECK(!run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(capture_contains("frame allocator"));
    ASTIA_CHECK(capture_contains("range invalid"));
}

ASTIA_TEST(frames_step_boots_with_usable_memory) {
    astia_test::map_arena();

    astia::boot::boot_info info{};

    info.memory.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);

    astia::init::context ctx{};

    context_for(ctx, info);

    reset_capture();

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() > 0);
    ASTIA_CHECK(!capture_contains("dropped"));
}

ASTIA_TEST(boot_reservations_collects_reserved_memory_regions) {
    astia::boot::boot_info info{};

    info.memory.add(0x40000000, 0x20000000, memory_type::usable);
    info.memory.add(0x5f800000, 0x800000, memory_type::reserved);

    // Stale contents from an earlier call are replaced, not appended to.
    memory_map reserved;

    reserved.add(0x1000, 0x1000, memory_type::reserved);

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x5f800000);
    ASTIA_CHECK(reserved[0].size == 0x800000);
    ASTIA_CHECK(reserved[0].type == memory_type::reserved);
}

ASTIA_TEST(boot_reservations_skips_framebuffer_already_reserved) {
    astia::boot::boot_info info{};

    // The scanout is reserved in the memory map and published as the
    // framebuffer with only its visible extent: one reservation, not two.
    info.memory.add(0x5f800000, 0x800000, memory_type::reserved);

    info.framebuffer.physical_address = 0x5f800000;
    info.framebuffer.width            = 1024;
    info.framebuffer.height           = 600;
    info.framebuffer.pitch            = 4096;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x5f800000);
    ASTIA_CHECK(reserved[0].size == 0x800000);
}

ASTIA_TEST(boot_reservations_keeps_framebuffer_without_memory_entry) {
    astia::boot::boot_info info{};

    info.memory.add(0x40000000, 0x20000000, memory_type::usable);

    info.framebuffer.physical_address = 0x50000000;
    info.framebuffer.width            = 1024;
    info.framebuffer.height           = 600;
    info.framebuffer.pitch            = 4096;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x50000000);
    ASTIA_CHECK(reserved[0].size == 4096ull * 600);
}

ASTIA_TEST(boot_reservations_rejects_wrapping_range) {
    astia::boot::boot_info info{};

    info.initrd.paddr = 0xfffffffffffff000ull;
    info.initrd.size  = 0x2000;

    memory_map reserved;

    ASTIA_CHECK(!astia::mm::boot_reservations(info, reserved));
}

ASTIA_TEST(boot_reservations_coalesces_partial_overlap) {
    astia::boot::boot_info info{};

    info.memory.add(0x1000, 0x3000, memory_type::reserved);

    info.boot_data.paddr = 0x2000;
    info.boot_data.size  = 0x2000;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x1000);
    ASTIA_CHECK(reserved[0].size == 0x3000);
}

ASTIA_TEST(boot_reservations_coalesces_adjacent_ranges) {
    astia::boot::boot_info info{};

    info.memory.add(0x1000, 0x1000, memory_type::reserved);

    info.initrd.paddr = 0x2000;
    info.initrd.size  = 0x1000;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x1000);
    ASTIA_CHECK(reserved[0].size == 0x2000);
}

ASTIA_TEST(boot_reservations_coalesces_bridged_ranges) {
    astia::boot::boot_info info{};

    // The middle range bridges two reservations that were separate when
    // they were added, so coalescing has to rescan after extending.
    info.memory.add(0x1000, 0x1000, memory_type::reserved);
    info.memory.add(0x3000, 0x1000, memory_type::reserved);

    info.boot_data.paddr = 0x2000;
    info.boot_data.size  = 0x1000;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == 1);
    ASTIA_CHECK(reserved[0].base == 0x1000);
    ASTIA_CHECK(reserved[0].size == 0x3000);
}

ASTIA_TEST(boot_reservations_dedups_at_capacity) {
    astia::boot::boot_info info{};

    // Gapped regions stay distinct, so the map is exactly full.
    for (astia::usz i = 0; i < memory_map::max_regions; ++i) {
        info.memory.add(0x10000000 + i * 0x2000, 0x1000, memory_type::reserved);
    }

    info.framebuffer.physical_address = 0x10000000;
    info.framebuffer.width            = 1;
    info.framebuffer.height           = 1;
    info.framebuffer.pitch            = 0x100;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == memory_map::max_regions);
}

ASTIA_TEST(boot_reservations_coalesces_at_capacity) {
    astia::boot::boot_info info{};

    for (astia::usz i = 0; i < memory_map::max_regions; ++i) {
        info.memory.add(0x10000000 + i * 0x2000, 0x1000, memory_type::reserved);
    }

    // Partial overlap with the first region only: merging frees its slot,
    // so the merged reservation still fits in the full map.
    info.boot_data.paddr = 0x10000800;
    info.boot_data.size  = 0x1000;

    memory_map reserved;

    ASTIA_CHECK(astia::mm::boot_reservations(info, reserved));
    ASTIA_CHECK(reserved.count() == memory_map::max_regions);
}

ASTIA_TEST(boot_reservations_fails_when_map_is_full) {
    astia::boot::boot_info info{};

    // Gapped so coalescing cannot collapse them: each one needs its slot.
    for (astia::usz i = 0; i < memory_map::max_regions; ++i) {
        info.memory.add(0x10000000 + i * 0x2000, 0x1000, memory_type::reserved);
    }

    info.boot_data.paddr = 0x70000000;
    info.boot_data.size  = 0x1000;

    memory_map reserved;

    ASTIA_CHECK(!astia::mm::boot_reservations(info, reserved));
}

ASTIA_TEST(frames_step_excludes_memory_reserved_regions) {
    astia_test::map_arena();

    astia::boot::boot_info info{};

    info.memory.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);

    astia::init::context ctx{};

    context_for(ctx, info);

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));

    const astia::usz baseline = astia::mm::kernel_frames().available_frames();

    ASTIA_CHECK(baseline > 0);

    constexpr astia::u64 reserved_size = 0x10000;

    info.memory.add(astia_test::arena_end - reserved_size, reserved_size,
                    memory_type::reserved);

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() ==
                baseline - reserved_size / allocator::frame_size);
}

ASTIA_TEST(frames_step_reports_dropped_regions_and_boots) {
    astia_test::map_arena();

    astia::boot::boot_info info{};

    info.memory.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    info.memory.add(astia_test::arena_end + allocator::frame_size + 0x100, 0x100,
                    memory_type::usable);

    astia::init::context ctx{};

    context_for(ctx, info);

    reset_capture();

    ASTIA_CHECK(run_step(astia::mm::step_frames(ctx)));
    ASTIA_CHECK(astia::mm::kernel_frames().initialized());
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() > 0);
    ASTIA_CHECK(capture_contains("dropped 1 usable region"));
}
