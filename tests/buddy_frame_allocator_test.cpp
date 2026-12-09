#include <astia/mm/buddy_frame_allocator.hpp>
#include <astia/mm/memory_map.hpp>

#include "arena.hpp"
#include "test.hpp"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace {
    using astia::mm::buddy_frame_allocator;
    using astia::mm::frame_flags;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    constexpr astia::u64 frame_size = buddy_frame_allocator::frame_size;

    void init_with_arena(buddy_frame_allocator& alloc) {
        astia_test::map_arena();

        memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);

        alloc.init(map);
    }

    astia::usz metadata_frames(const buddy_frame_allocator& alloc) {
        return (alloc.metadata_size() + frame_size - 1) / frame_size;
    }

    bool intersects(astia::u64 base, astia::u64 size, astia::u64 other_base,
                    astia::u64 other_size) {
        return base < other_base + other_size && other_base < base + size;
    }
} // namespace

ASTIA_TEST(buddy_tracks_usable_extent) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == astia_test::arena_end / frame_size);
    // All 8 MiB of the arena are usable, minus the 2-frame kernel image and
    // the frames the metadata blob needs.
    ASTIA_CHECK(alloc.available_frames() ==
                astia_test::arena_size / frame_size -
                    astia_test::kernel_image_size / frame_size - metadata_frames(alloc));
    ASTIA_CHECK(!buddy_frame_allocator().initialized());
}

ASTIA_TEST(buddy_never_returns_reserved_frames) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 frame = alloc.alloc(1);

    ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);
    ASTIA_CHECK((frame % frame_size) == 0);
    ASTIA_CHECK(frame >= astia_test::arena_base + astia_test::kernel_image_size);
    ASTIA_CHECK(frame < astia_test::arena_end);
    ASTIA_CHECK(
        !intersects(frame, frame_size, alloc.metadata_physical(), alloc.metadata_size()));

    // And, being a real host address, it is safe to touch.
    *reinterpret_cast<volatile astia::u64*>(frame) = 0xabc;
}

ASTIA_TEST(buddy_allocates_contiguous_aligned_run) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 first = alloc.alloc(4);

    ASTIA_CHECK(first != buddy_frame_allocator::invalid_frame);
    // An order-2 block is 4-frame aligned.
    ASTIA_CHECK(first % (4 * frame_size) == 0);

    for (astia::usz i = 0; i < 4; ++i)
        *reinterpret_cast<volatile astia::u64*>(first + i * frame_size) = i;

    alloc.release(first, 4);
}

ASTIA_TEST(buddy_tracks_free_count) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz before = alloc.available_frames();
    const astia::u64 frame  = alloc.alloc(3);

    ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == before - 3);

    alloc.release(frame, 3);
    ASTIA_CHECK(alloc.available_frames() == before);
}

ASTIA_TEST(buddy_release_range_rounds_inward) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz before = alloc.available_frames();
    const astia::u64 first  = alloc.alloc(8);

    ASTIA_CHECK(first != buddy_frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == before - 8);

    // The span covers the middle six frames plus a byte at each end.
    alloc.release_range(first + 1, 8 * frame_size - 2);

    ASTIA_CHECK(alloc.available_frames() == before - 2);

    ASTIA_CHECK(alloc.alloc(1) != buddy_frame_allocator::invalid_frame);
}

ASTIA_TEST(buddy_zeroes_on_request) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 frame = alloc.alloc(1);

    ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);

    auto* words = reinterpret_cast<astia::u64*>(frame);

    for (astia::usz i = 0; i < frame_size / sizeof(astia::u64); ++i)
        words[i] = 0xdeadbeefcafef00dull;

    alloc.release(frame, 1);

    const astia::u64 again = alloc.alloc(1, frame_flags::zeroed);

    ASTIA_CHECK(again != buddy_frame_allocator::invalid_frame);

    const auto* fresh = reinterpret_cast<const astia::u64*>(again);

    bool zeroed = true;

    for (astia::usz i = 0; i < frame_size / sizeof(astia::u64); ++i)
        zeroed = zeroed && fresh[i] == 0;

    ASTIA_CHECK(zeroed);
}

ASTIA_TEST(buddy_respects_physical_limit) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 limit = astia_test::arena_base + astia_test::arena_size / 2;

    for (int i = 0; i < 16; ++i) {
        const astia::u64 frame = alloc.alloc(4, frame_flags::none, limit);

        ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);
        ASTIA_CHECK(frame + 4 * frame_size <= limit);
    }

    // Nothing can live below the arena's own base.
    ASTIA_CHECK(alloc.alloc(1, frame_flags::none, astia_test::arena_base) ==
                buddy_frame_allocator::invalid_frame);
}

ASTIA_TEST(buddy_rejects_impossible_requests) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    ASTIA_CHECK(alloc.alloc(0) == buddy_frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.alloc(alloc.available_frames() + 1) ==
                buddy_frame_allocator::invalid_frame);
}

ASTIA_TEST(buddy_parks_metadata_after_kernel_without_boot_ranges) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    ASTIA_CHECK(alloc.metadata_physical() ==
                astia_test::arena_base + astia_test::kernel_image_size);
}

ASTIA_TEST(buddy_metadata_avoids_boot_ranges) {
    buddy_frame_allocator alloc;

    astia_test::map_arena();

    const astia::u64 initrd_base = astia_test::arena_base + astia_test::kernel_image_size;
    const astia::u64 initrd_size = 64 * frame_size;

    memory_map map;
    memory_map reserved;

    map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    reserved.add(initrd_base, initrd_size, memory_type::reserved);

    alloc.init(map, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(!intersects(alloc.metadata_physical(), alloc.metadata_size(), initrd_base,
                            initrd_size));
    ASTIA_CHECK(alloc.metadata_physical() >= initrd_base + initrd_size);

    const astia::usz free_frames = astia_test::arena_size / frame_size -
                                   astia_test::kernel_image_size / frame_size -
                                   metadata_frames(alloc) - initrd_size / frame_size;

    ASTIA_CHECK(alloc.available_frames() == free_frames);

    // Hand out a good part of the pool one frame at a time: no result may
    // intersect the reserved range or the metadata.
    for (astia::usz i = 0; i < 256; ++i) {
        const astia::u64 frame = alloc.alloc(1);

        ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= astia_test::arena_base);
        ASTIA_CHECK(frame < astia_test::arena_end);
        ASTIA_CHECK(!intersects(frame, frame_size, initrd_base, initrd_size));
        ASTIA_CHECK(!intersects(frame, frame_size, alloc.metadata_physical(),
                                alloc.metadata_size()));
    }
}

ASTIA_TEST(buddy_ignores_wrapping_usable_region) {
    buddy_frame_allocator alloc;

    astia_test::map_arena();

    memory_map map;

    map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    ASTIA_CHECK(!map.try_add(0xffffffffffffffffull, 1, memory_type::usable));

    alloc.init(map);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == astia_test::arena_end / frame_size);
    ASTIA_CHECK(alloc.available_frames() ==
                astia_test::arena_size / frame_size -
                    astia_test::kernel_image_size / frame_size - metadata_frames(alloc));
}

ASTIA_TEST(buddy_reports_no_usable_memory) {
    buddy_frame_allocator alloc;

    memory_map map;

    const auto result = alloc.init(map);

    ASTIA_CHECK(!result.ok());
    ASTIA_CHECK(result.error == buddy_frame_allocator::init_error::no_usable_memory);
    ASTIA_CHECK(!alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == 0);
    ASTIA_CHECK(result.usable_end == 0);
    ASTIA_CHECK(result.metadata_bytes == 0);
}

ASTIA_TEST(buddy_reports_no_metadata_span) {
    buddy_frame_allocator alloc;

    memory_map map;

    // One frame at the top of the physical range: the map accepts it, but the
    // metadata sized for that extent cannot fit inside it.
    map.add(0xffffffffffffe000ull, frame_size, memory_type::usable);

    const auto result = alloc.init(map);

    ASTIA_CHECK(!result.ok());
    ASTIA_CHECK(result.error == buddy_frame_allocator::init_error::no_metadata_span);
    ASTIA_CHECK(!alloc.initialized());
    ASTIA_CHECK(result.usable_end == 0xfffffffffffff000ull);
    ASTIA_CHECK(result.metadata_bytes > frame_size);
    ASTIA_CHECK(result.dropped_regions == 0);
}

ASTIA_TEST(buddy_failed_reinit_keeps_previous_state) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz before = alloc.available_frames();

    memory_map empty;

    ASTIA_CHECK(!alloc.init(empty).ok());
    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.available_frames() == before);
}

ASTIA_TEST(buddy_reserve_removes_frames) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::u64 frame = alloc.alloc(1);

    ASTIA_CHECK(frame != buddy_frame_allocator::invalid_frame);

    alloc.release(frame, 1);

    const astia::usz before = alloc.available_frames();

    alloc.reserve(frame, 3 * frame_size);

    ASTIA_CHECK(alloc.available_frames() == before - 3);

    for (astia::usz i = 0; i < 16; ++i) {
        const astia::u64 taken = alloc.alloc(1);

        ASTIA_CHECK(taken != buddy_frame_allocator::invalid_frame);
        ASTIA_CHECK(!intersects(taken, frame_size, frame, 3 * frame_size));
    }
}

ASTIA_TEST(buddy_concurrent_churn) {
    buddy_frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz initial = alloc.available_frames();

    constexpr unsigned threads = 4;
    constexpr unsigned rounds  = 20000;

    std::atomic<unsigned> failures{0};
    std::atomic<unsigned> corruption{0};

    std::vector<std::thread> workers;

    workers.reserve(threads);

    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            for (unsigned round = 0; round < rounds; ++round) {
                const astia::usz count = 1 + (round + t) % 8;

                astia::u64 frame = alloc.alloc(count);

                for (unsigned retry = 0;
                     frame == buddy_frame_allocator::invalid_frame && retry < 100;
                     ++retry)
                    frame = alloc.alloc(count);

                if (frame == buddy_frame_allocator::invalid_frame) {
                    ++failures;

                    continue;
                }

                for (astia::usz i = 0; i < count; ++i) {
                    const astia::u64 value = (astia::u64{1} << 56) |
                                             (astia::u64(t) << 48) |
                                             (astia::u64(round) << 8) | i;

                    *reinterpret_cast<volatile astia::u64*>(frame + i * frame_size) =
                        value;
                }

                for (astia::usz i = 0; i < count; ++i) {
                    const astia::u64 expected = (astia::u64{1} << 56) |
                                                (astia::u64(t) << 48) |
                                                (astia::u64(round) << 8) | i;
                    const astia::u64 value =
                        *reinterpret_cast<volatile astia::u64*>(frame + i * frame_size);

                    if (value != expected)
                        ++corruption;
                }

                alloc.release(frame, count);
            }
        });
    }

    for (auto& worker : workers)
        worker.join();

    ASTIA_CHECK(failures.load() == 0);
    ASTIA_CHECK(corruption.load() == 0);
    ASTIA_CHECK(alloc.available_frames() == initial);
}
