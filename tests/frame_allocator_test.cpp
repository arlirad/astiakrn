#include <astia/boot/virt/pvh.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/strings.hpp>

#include "arena.hpp"
#include "test.hpp"

namespace {
    using astia::mm::frame_allocator;
    using astia::mm::frame_flags;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    struct raw_start_info {
        astia::u32 magic;
        astia::u32 version;
        astia::u32 flags;
        astia::u32 nr_modules;
        astia::u64 modlist_paddr;
        astia::u64 cmdline_paddr;
        astia::u64 rsdp_paddr;
        astia::u64 memmap_paddr;
        astia::u32 memmap_entries;
        astia::u32 reserved;
    };

    struct raw_memmap_entry {
        astia::u64 addr;
        astia::u64 size;
        astia::u32 type;
        astia::u32 reserved;
    };

    bool parse_memmap(const raw_memmap_entry* entries, astia::u32 count,
                      astia::boot::boot_info& out) {
        raw_start_info info = {};

        info.magic          = 0x336EC578u;
        info.version        = 1;
        info.memmap_paddr   = reinterpret_cast<astia::u64>(entries);
        info.memmap_entries = count;

        return astia::boot::virt::parse_start_info(
            astia::span<const astia::u8>(reinterpret_cast<const astia::u8*>(&info),
                                         sizeof(info)),
            astia::span<const astia::u8>::bytes(0, static_cast<astia::usz>(-1)), out);
    }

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

    // Whole frames inside a span. Mirrors frame_allocator::mark_range(..., false):
    // ceil the start and floor the end, so partial edge frames are not counted.
    astia::u64 whole_frames(const memory_map& map) {
        astia::u64 frames = 0;

        for (const auto& region : map) {
            const astia::u64 start = astia::align_up(region.base, frame_size);
            const astia::u64 end =
                astia::align_down(region.base + region.size, frame_size);

            if (end > start)
                frames += (end - start) / frame_size;
        }

        return frames;
    }

    void check_unaligned_usable_region(const memory_map& map, astia::u64 base,
                                       astia::u64 size) {
        frame_allocator alloc;

        alloc.init(map);

        const astia::u64 end     = base + size;
        const astia::u64 aligned = astia::align_up(base, frame_size);

        ASTIA_CHECK(alloc.initialized());
        ASTIA_CHECK(alloc.total_frames() == end / frame_size);
        ASTIA_CHECK(alloc.available_frames() ==
                    end / frame_size - aligned / frame_size - bitmap_frames(alloc));

        const astia::usz free_frames = alloc.available_frames();

        for (astia::usz i = 0; i < free_frames; ++i) {
            const astia::u64 frame = alloc.alloc(1);

            ASTIA_CHECK(frame != frame_allocator::invalid_frame);
            ASTIA_CHECK(frame >= aligned);
            ASTIA_CHECK(frame < end / frame_size * frame_size);
        }

        ASTIA_CHECK(alloc.available_frames() == 0);
        ASTIA_CHECK(alloc.alloc(1) == frame_allocator::invalid_frame);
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

ASTIA_TEST(frame_allocator_release_range_rounds_inward) {
    frame_allocator alloc;

    init_with_arena(alloc);

    const astia::usz before = alloc.available_frames();
    const astia::u64 first  = alloc.alloc(4);

    ASTIA_CHECK(first != frame_allocator::invalid_frame);
    ASTIA_CHECK(alloc.available_frames() == before - 4);

    // The span covers the middle two frames plus a byte at each end, so only
    // those two whole frames become free again.
    alloc.release_range(first + 1, 4 * frame_size - 2);

    ASTIA_CHECK(alloc.available_frames() == before - 2);
    ASTIA_CHECK(alloc.alloc(1) == first + frame_size);
    ASTIA_CHECK(alloc.alloc(1) == first + 2 * frame_size);
    // The partial frames at both ends stayed allocated.
    ASTIA_CHECK(alloc.alloc(1) == first + 4 * frame_size);
    ASTIA_CHECK(alloc.available_frames() == before - 5);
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

ASTIA_TEST(frame_allocator_reports_no_usable_memory) {
    frame_allocator alloc;

    memory_map map;

    const auto result = alloc.init(map);

    ASTIA_CHECK(!result.ok());
    ASTIA_CHECK(result.error == frame_allocator::init_error::no_usable_memory);
    ASTIA_CHECK(
        astia::string_view::from_c_str(frame_allocator::init_error_text(result.error))
            .equals(astia::string_view::from_c_str("no usable memory")));
    ASTIA_CHECK(!alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == 0);
    ASTIA_CHECK(result.usable_end == 0);
    ASTIA_CHECK(result.bitmap_bytes == 0);
}

ASTIA_TEST(frame_allocator_reports_no_bitmap_span) {
    frame_allocator alloc;

    memory_map map;

    // One frame at the top of the 52-bit physical range: the map accepts the
    // range, but the bitmap sized for that extent cannot fit inside it.
    map.add(0xffffffffffffe000ull, frame_size, memory_type::usable);

    const auto result = alloc.init(map);

    ASTIA_CHECK(!result.ok());
    ASTIA_CHECK(result.error == frame_allocator::init_error::no_bitmap_span);
    ASTIA_CHECK(
        astia::string_view::from_c_str(frame_allocator::init_error_text(result.error))
            .equals(astia::string_view::from_c_str("no span can hold the bitmap")));
    ASTIA_CHECK(!alloc.initialized());
    ASTIA_CHECK(result.usable_end == 0xfffffffffffff000ull);
    ASTIA_CHECK(result.bitmap_bytes > frame_size);
    ASTIA_CHECK(result.dropped_regions == 0);
}

ASTIA_TEST(frame_allocator_reports_dropped_regions_but_still_initializes) {
    frame_allocator alloc;

    astia_test::map_arena();

    memory_map map;

    map.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    // A usable tail smaller than one frame is dropped, not counted as free.
    map.add(astia_test::arena_end + frame_size + 0x100, 0x100, memory_type::usable);

    const auto result = alloc.init(map);

    ASTIA_CHECK(result.ok());
    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(result.dropped_regions == 1);
    ASTIA_CHECK(alloc.available_frames() > 0);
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

ASTIA_TEST(frame_allocator_narrow_unaligned_region_frees_nothing) {
    astia_test::map_arena();

    const astia::u64 host_end     = astia_test::arena_base + 0x10000;
    const astia::u64 partial_base = astia_test::arena_base + 0x100000 - 0x100;

    memory_map map;

    map.add(astia_test::arena_base, 0x10000, memory_type::usable);
    map.add(partial_base, 0x100, memory_type::usable);

    frame_allocator alloc;

    alloc.init(map);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == (partial_base + 0x100) / frame_size);
    ASTIA_CHECK(alloc.available_frames() ==
                0x10000 / frame_size - astia_test::kernel_image_size / frame_size -
                    bitmap_frames(alloc));

    const astia::usz free_frames = alloc.available_frames();

    for (astia::usz i = 0; i < free_frames; ++i) {
        const astia::u64 frame = alloc.alloc(1);

        ASTIA_CHECK(frame != frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= astia_test::arena_base);
        ASTIA_CHECK(frame < host_end);
    }

    ASTIA_CHECK(alloc.available_frames() == 0);
    ASTIA_CHECK(alloc.alloc(1) == frame_allocator::invalid_frame);
}

ASTIA_TEST(frame_allocator_frees_only_whole_unaligned_frames) {
    astia_test::map_arena();

    const astia::u64 base = astia_test::arena_base + 0x100000 + 0x100;
    const astia::u64 size = 0x10000;

    memory_map map;

    map.add(base, size, memory_type::usable);

    check_unaligned_usable_region(map, base, size);
}

ASTIA_TEST(frame_allocator_aligned_region_is_unchanged) {
    astia_test::map_arena();

    const astia::u64 base = astia_test::arena_base + 0x100000;
    const astia::u64 size = 0x10000;

    memory_map map;

    map.add(base, size, memory_type::usable);

    frame_allocator alloc;

    alloc.init(map);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.available_frames() == size / frame_size - bitmap_frames(alloc));
    ASTIA_CHECK(alloc.alloc(1) == base + bitmap_frames(alloc) * frame_size);
}

ASTIA_TEST(frame_allocator_does_not_free_partially_reserved_frame) {
    astia_test::map_arena();

    // The exact ingestion contract from the issue in host coordinates: the
    // usable span starts inside a frame that a reservation also touches.
    const astia::u64 target      = astia_test::arena_base + 0x100000;
    const astia::u64 usable_base = target + 0x100;
    const astia::u64 usable_size = 0x1000;
    const astia::u64 work_base   = astia_test::arena_base + 0x200000;
    const astia::u64 work_size   = 0x200000;

    memory_map usable;
    memory_map reserved;

    usable.add(usable_base, usable_size, memory_type::usable);
    usable.add(work_base, work_size, memory_type::usable);
    reserved.add(target, 0x200, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 2);
    ASTIA_CHECK(sanitized[0].base == target + 0x200);
    ASTIA_CHECK(sanitized[0].size == 0xf00);

    frame_allocator alloc;

    alloc.init(sanitized, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.total_frames() == (work_base + work_size) / frame_size);
    ASTIA_CHECK(alloc.available_frames() ==
                whole_frames(sanitized) - bitmap_frames(alloc));

    const astia::usz total = alloc.available_frames();

    for (astia::usz index = 0; index < total; ++index) {
        const astia::u64 frame = alloc.alloc(1);

        ASTIA_CHECK(frame != frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= work_base);
        ASTIA_CHECK(frame < work_base + work_size);
    }

    ASTIA_CHECK(alloc.available_frames() == 0);
}

ASTIA_TEST(frame_allocator_does_not_widen_usable_region_to_frame_edge) {
    astia_test::map_arena();

    // Two sub-frame usable spans, one at each edge of a frame. Widening either
    // outward would free a frame the map never described as usable.
    const astia::u64 target    = astia_test::arena_base + 0x100000;
    const astia::u64 head_base = target + 0x100;
    const astia::u64 head_size = 0x800;
    const astia::u64 tail_base = target + 0x2000;
    const astia::u64 tail_size = 0x100;
    const astia::u64 work_base = astia_test::arena_base + 0x200000;
    const astia::u64 work_size = 0x200000;

    memory_map usable;

    usable.add(head_base, head_size, memory_type::usable);
    usable.add(tail_base, tail_size, memory_type::usable);
    usable.add(work_base, work_size, memory_type::usable);

    memory_map reserved;
    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 3);
    ASTIA_CHECK(sanitized[0].base == head_base);
    ASTIA_CHECK(sanitized[0].size == head_size);
    ASTIA_CHECK(sanitized[1].base == tail_base);
    ASTIA_CHECK(sanitized[1].size == tail_size);

    frame_allocator alloc;

    alloc.init(sanitized, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.available_frames() ==
                whole_frames(sanitized) - bitmap_frames(alloc));

    const astia::usz total = alloc.available_frames();

    for (astia::usz index = 0; index < total; ++index) {
        const astia::u64 frame = alloc.alloc(1);

        ASTIA_CHECK(frame != frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= work_base);
        ASTIA_CHECK(frame < work_base + work_size);
    }

    ASTIA_CHECK(alloc.available_frames() == 0);
}

ASTIA_TEST(frame_allocator_aligned_sanitized_range_is_unchanged) {
    astia_test::map_arena();

    const astia::u64 base = astia_test::arena_base + 0x100000;
    const astia::u64 size = 0x10000;

    memory_map usable;

    usable.add(base, size, memory_type::usable);

    memory_map reserved;
    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 1);
    ASTIA_CHECK(sanitized[0].base == base);
    ASTIA_CHECK(sanitized[0].size == size);

    frame_allocator alloc;

    alloc.init(sanitized, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.available_frames() == size / frame_size - bitmap_frames(alloc));
    ASTIA_CHECK(alloc.alloc(1) == base + bitmap_frames(alloc) * frame_size);
}

ASTIA_TEST(frame_allocator_uses_parsed_unaligned_region_safely) {
    const astia::u64 base = astia_test::arena_base + 0x100000 + 0x100;
    const astia::u64 size = 0x10000;

    const raw_memmap_entry entries[1] = {{base, size, 1, 0}};

    astia::boot::boot_info info{};

    ASTIA_CHECK(parse_memmap(entries, 1, info));
    ASTIA_CHECK(info.memory.count() == 1);

    astia_test::map_arena();

    check_unaligned_usable_region(info.memory, base, size);
}
