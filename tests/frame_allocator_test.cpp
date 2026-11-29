#include <astia/mm/frame_allocator.hpp>

#include "arena.hpp"
#include "test.hpp"

namespace {
    using astia::mm::frame_allocator;
    using astia::mm::frame_flags;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    // A fresh allocator per test, built from the shared arena window.
    void init_with_arena(frame_allocator& alloc) {
        astia_test::map_arena();

        memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
        alloc.init(map);
    }

    constexpr astia::u64 frame_size = 4096;

    astia::usz bitmap_bytes(const frame_allocator& alloc) {
        return ((alloc.total_frames() + 63) / 64) * sizeof(astia::u64);
    }

    astia::u64 bitmap_frames(const frame_allocator& alloc) {
        return (bitmap_bytes(alloc) + frame_size - 1) / frame_size;
    }

    bool intersects(astia::u64 base, astia::u64 size, astia::u64 other_base,
                    astia::u64 other_size) {
        return base < other_base + other_size && other_base < base + size;
    }
} // namespace

ASTIA_TEST(frame_allocator_tracks_usable_extent) {
    frame_allocator alloc;

    init_with_arena(alloc);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == astia_test::arena_end / frame_size);
    // All 8 MiB of the arena are usable, minus the 2-frame kernel image and
    // the 2 frames the bitmap needs (544 words * 8 bytes).
    ASTIA_CHECK(alloc.available_frames() == astia_test::arena_size / frame_size - 4);
    ASTIA_CHECK(!frame_allocator().initialized());
}

ASTIA_TEST(frame_allocator_never_returns_reserved_frames) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 frame = alloc.alloc(1);

    ASTIA_CHECK(frame != frame_allocator::invalid_frame);
    ASTIA_CHECK((frame % frame_size) == 0);
    // Past the kernel image (and the bitmap parked right after it).
    ASTIA_CHECK(frame >= astia_test::arena_base + astia_test::kernel_image_size);
    ASTIA_CHECK(frame < astia_test::arena_end);

    // And, being a real host address, it is safe to touch.
    *reinterpret_cast<volatile astia::u64*>(frame) = 0xabc;
}

ASTIA_TEST(frame_allocator_allocates_contiguous_run) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 first = alloc.alloc(4);

    ASTIA_CHECK(first != frame_allocator::invalid_frame);

    // The next single frame starts right after the four-frame run.
    const astia::u64 next = alloc.alloc(1);

    ASTIA_CHECK(next == first + 4 * frame_size);
}

ASTIA_TEST(frame_allocator_tracks_free_count) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz before = alloc.available_frames();
    const astia::u64 frame  = alloc.alloc(3);

    ASTIA_CHECK(frame != frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == before - 3);

    alloc.release(frame, 3);
    ASTIA_CHECK(alloc.available_frames() == before);
    // The freed run is the first free run again.
    ASTIA_CHECK(alloc.alloc(3) == frame);
}

ASTIA_TEST(frame_allocator_zeroes_on_request) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 frame = alloc.alloc(1);
    auto*            words = reinterpret_cast<astia::u64*>(frame);

    for (astia::usz i = 0; i < frame_size / sizeof(astia::u64); ++i) {
        words[i] = 0xdeadbeefcafef00dull;
    }

    alloc.release(frame, 1);

    const astia::u64 again = alloc.alloc(1, frame_flags::zeroed);

    ASTIA_CHECK(again == frame);

    bool zeroed = true;

    for (astia::usz i = 0; i < frame_size / sizeof(astia::u64); ++i) {
        zeroed = zeroed && (words[i] == 0);
    }

    ASTIA_CHECK(zeroed);
}

ASTIA_TEST(frame_allocator_respects_physical_limit) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 first = alloc.alloc(1);

    ASTIA_CHECK(first != frame_allocator::invalid_frame);
    alloc.release(first, 1);

    const astia::u64 limit = first + 4 * frame_size;

    ASTIA_CHECK(alloc.alloc(4, frame_flags::none, limit) == first);
    ASTIA_CHECK(alloc.alloc(1, frame_flags::none, limit) ==
                frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.alloc(1, frame_flags::none, astia_test::arena_base) ==
                frame_allocator::invalid_frame);
}

ASTIA_TEST(frame_allocator_rejects_impossible_requests) {
    frame_allocator alloc;

    init_with_arena(alloc);

    ASTIA_CHECK(alloc.alloc(0) == frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.alloc(alloc.available_frames() + 1) ==
                frame_allocator::invalid_frame);

    // Even a request that fits exactly is satisfied.
    const astia::usz free_frames = alloc.available_frames();

    ASTIA_CHECK(alloc.alloc(free_frames) != frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == 0);
}

ASTIA_TEST(frame_allocator_parks_bitmap_after_kernel_without_boot_ranges) {
    frame_allocator alloc;

    init_with_arena(alloc);

    // With nothing to avoid, the bitmap keeps its historical spot.
    ASTIA_CHECK(alloc.bitmap_physical() ==
                astia_test::arena_base + astia_test::kernel_image_size);
}

ASTIA_TEST(frame_allocator_bitmap_avoids_boot_ranges) {
    frame_allocator alloc;

    astia_test::map_arena();

    // A loader that packs the initrd directly behind the kernel image: the
    // historical bitmap address lands inside it.
    const astia::u64 initrd_base = astia_test::arena_base + astia_test::kernel_image_size;
    const astia::u64 initrd_size = 64 * frame_size;

    memory_map map;
    memory_map reserved;

    map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    reserved.add(initrd_base, initrd_size, memory_type::reserved);

    alloc.init(map, reserved);

    ASTIA_CHECK(alloc.initialized());
    // The bitmap moved past the initrd instead of being written over it.
    ASTIA_CHECK(!intersects(alloc.bitmap_physical(), bitmap_bytes(alloc), initrd_base,
                            initrd_size));
    ASTIA_CHECK(alloc.bitmap_physical() >= initrd_base + initrd_size);
    ASTIA_CHECK(alloc.bitmap_physical() + bitmap_bytes(alloc) <= astia_test::arena_end);

    // The only frames lost are the reserved ones and the bitmap's own.
    const astia::usz free_frames = astia_test::arena_size / frame_size -
                                   astia_test::kernel_image_size / frame_size -
                                   bitmap_frames(alloc) - initrd_size / frame_size;

    ASTIA_CHECK(alloc.available_frames() == free_frames);
    ASTIA_CHECK(alloc.alloc(free_frames) != frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == 0);

    // Rebuild and hand out every frame one at a time: no result may
    // intersect any reserved range.
    frame_allocator checked;

    checked.init(map, reserved);

    const astia::usz total = checked.available_frames();

    for (astia::usz i = 0; i < total; ++i) {
        const astia::u64 frame = checked.alloc(1);

        ASTIA_CHECK(frame != frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= astia_test::arena_base);
        ASTIA_CHECK(frame < astia_test::arena_end);
        ASTIA_CHECK(!intersects(frame, frame_size, initrd_base, initrd_size));
    }

    ASTIA_CHECK(checked.available_frames() == 0);
}

ASTIA_TEST(frame_allocator_ignores_wrapping_usable_region) {
    frame_allocator alloc;

    astia_test::map_arena();

    memory_map map;

    map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    ASTIA_CHECK(!map.try_add(0xffffffffffffffffull, 1, memory_type::usable));

    alloc.init(map);

    // The rejected region never widened the extent used to size the bitmap.
    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == astia_test::arena_end / frame_size);
    ASTIA_CHECK(alloc.available_frames() == astia_test::arena_size / frame_size - 4);
}

ASTIA_TEST(frame_allocator_uses_minimum_free_block_for_bitmap) {
    frame_allocator alloc;

    astia_test::map_arena();

    // The kernel image is the entire first usable region; only a small block
    // far above it can hold the bitmap.
    const astia::u64 small_base = astia_test::arena_base + 0x100000;
    const astia::u64 small_size = 4 * frame_size;

    memory_map map;

    map.add(astia_test::arena_base, astia_test::kernel_image_size, memory_type::usable);
    map.add(small_base, small_size, memory_type::usable);

    alloc.init(map);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.bitmap_physical() >= small_base);
    ASTIA_CHECK(alloc.bitmap_physical() + bitmap_bytes(alloc) <= small_base + small_size);
    ASTIA_CHECK(alloc.available_frames() ==
                small_size / frame_size - bitmap_frames(alloc));

    // A block that is just large enough still yields the remaining frames.
    const astia::usz free_frames = alloc.available_frames();

    ASTIA_CHECK(free_frames > 0);
    ASTIA_CHECK(alloc.alloc(free_frames) != frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == 0);
}
