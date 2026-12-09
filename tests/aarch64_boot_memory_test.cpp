#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/memory_map.hpp>

#include "support/arena.hpp"
#include "support/test.hpp"

namespace {
    using astia::operator""_kib;
    using astia::operator""_mib;
    using astia::mm::frame_allocator;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    constexpr astia::u64 frame_size = 4096;
    constexpr astia::u64 mib        = 1_mib;

    astia::usz bitmap_bytes(const frame_allocator& alloc) {
        return ((alloc.total_frames() + 63) / 64) * sizeof(astia::u64);
    }

    astia::usz bitmap_frames(const frame_allocator& alloc) {
        return (bitmap_bytes(alloc) + frame_size - 1) / frame_size;
    }

    bool intersects(astia::u64 base, astia::u64 size, astia::u64 other_base,
                    astia::u64 other_size) {
        return base < other_base + other_size && other_base < base + size;
    }

    astia::u64 region_frames(const memory_map& map) {
        astia::u64 frames = 0;

        for (const auto& region : map) {
            frames += region.size / frame_size;
        }

        return frames;
    }
} // namespace

ASTIA_TEST(aarch64_reserved_ranges_leave_the_usable_set) {
    memory_map usable;
    memory_map reserved;

    usable.add(0x40000000ULL, 256 * mib, memory_type::usable);
    reserved.add(0x48000000ULL, 0x2000, memory_type::reserved);
    reserved.add(0x49000000ULL, 0x10000, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));

    ASTIA_CHECK(sanitized.count() == 3);
    ASTIA_CHECK(sanitized[0].base == 0x40000000ULL);
    ASTIA_CHECK(sanitized[0].size == 0x08000000ULL);
    ASTIA_CHECK(sanitized[1].base == 0x48002000ULL);
    ASTIA_CHECK(sanitized[1].size == 0x00ffe000ULL);
    ASTIA_CHECK(sanitized[2].base == 0x49010000ULL);
    ASTIA_CHECK(sanitized[2].size == 0x06ff0000ULL);

    for (const auto& region : sanitized) {
        ASTIA_CHECK(!intersects(region.base, region.size, 0x48000000ULL, 0x2000));
        ASTIA_CHECK(!intersects(region.base, region.size, 0x49000000ULL, 0x10000));
    }
}

ASTIA_TEST(aarch64_unaligned_reservation_is_subtracted_exactly) {
    memory_map usable;
    memory_map reserved;

    usable.add(0x40000000ULL, 256 * mib, memory_type::usable);
    reserved.add(0x48000ff8ULL, 0x10, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 2);
    ASTIA_CHECK(sanitized[0].base == 0x40000000ULL);
    ASTIA_CHECK(sanitized[0].size == 0x08000ff8ULL);
    ASTIA_CHECK(sanitized[1].base == 0x48001008ULL);
    ASTIA_CHECK(sanitized[1].size == 0x07ffeff8ULL);

    for (const auto& region : sanitized) {
        ASTIA_CHECK(!intersects(region.base, region.size, 0x48000ff8ULL, 0x10));
    }
}

ASTIA_TEST(aarch64_reservations_outside_usable_are_ignored) {
    memory_map usable;
    memory_map reserved;

    usable.add(0x40000000ULL, 256 * mib, memory_type::usable);
    reserved.add(0x30000000ULL, 0x1000, memory_type::reserved);
    reserved.add(0x60000000ULL, 0x1000, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));
    ASTIA_CHECK(sanitized.count() == 1);
    ASTIA_CHECK(sanitized[0].base == 0x40000000ULL);
    ASTIA_CHECK(sanitized[0].size == 256 * mib);
}

ASTIA_TEST(aarch64_usable_set_rejects_a_split_that_does_not_fit) {
    memory_map usable;
    memory_map reserved;

    usable.add(0x40000000ULL, 256 * mib, memory_type::usable);

    for (astia::usz index = 0; index < memory_map::max_regions; ++index) {
        reserved.add(0x41000000ULL + index * 0x2000, 0x1000, memory_type::reserved);
    }

    memory_map sanitized;

    ASTIA_CHECK(!astia::mm::usable_without_reserved(usable, reserved, sanitized));
}

ASTIA_TEST(aarch64_sanitized_set_never_allocates_reserved_frames) {
    constexpr astia::u64 reserved_base = astia_test::arena_base + 2 * mib;

    constexpr astia::u64 reserved_size = 64_kib;

    astia_test::map_arena();

    memory_map usable;
    memory_map reserved;

    usable.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    reserved.add(astia_test::arena_base, astia_test::kernel_image_size,
                 memory_type::reserved);
    reserved.add(reserved_base, reserved_size, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));

    frame_allocator alloc;

    alloc.init(sanitized, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(!intersects(alloc.bitmap_physical(), bitmap_bytes(alloc), reserved_base,
                            reserved_size));

    const astia::u64 free_frames = region_frames(sanitized) - bitmap_frames(alloc);

    ASTIA_CHECK(alloc.total_frames() == astia_test::arena_end / frame_size);
    ASTIA_CHECK(alloc.available_frames() == free_frames);

    const astia::usz total = alloc.available_frames();

    for (astia::usz index = 0; index < total; ++index) {
        const astia::u64 frame = alloc.alloc(1);

        ASTIA_CHECK(frame != frame_allocator::invalid_frame);
        ASTIA_CHECK(frame >= astia_test::arena_base);
        ASTIA_CHECK(frame < astia_test::arena_end);
        ASTIA_CHECK(!intersects(frame, frame_size, reserved_base, reserved_size));
        ASTIA_CHECK(!intersects(frame, frame_size, astia_test::arena_base,
                                astia_test::kernel_image_size));
    }

    ASTIA_CHECK(alloc.available_frames() == 0);
}

ASTIA_TEST(aarch64_bitmap_keeps_clear_of_reserved_boot_data) {
    constexpr astia::u64 reserved_base =
        astia_test::arena_base + astia_test::kernel_image_size;

    constexpr astia::u64 reserved_size = 32_kib;

    astia_test::map_arena();

    memory_map usable;
    memory_map reserved;

    usable.add(astia_test::arena_base, astia_test::arena_size, memory_type::usable);
    reserved.add(reserved_base, reserved_size, memory_type::reserved);

    memory_map sanitized;

    ASTIA_CHECK(astia::mm::usable_without_reserved(usable, reserved, sanitized));

    frame_allocator alloc;

    alloc.init(sanitized, reserved);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(!intersects(alloc.bitmap_physical(), bitmap_bytes(alloc), reserved_base,
                            reserved_size));
    ASTIA_CHECK(alloc.bitmap_physical() >= reserved_base + reserved_size);
}

ASTIA_TEST(aarch64_only_free_block_large_enough_for_the_bitmap) {
    constexpr astia::u64 block_base = astia_test::arena_base + 0x4000;
    constexpr astia::u64 block_size = 2 * frame_size;

    memory_map usable;

    usable.add(block_base, block_size, memory_type::usable);

    frame_allocator alloc;

    alloc.init(usable);

    ASTIA_CHECK(alloc.initialized());
    ASTIA_CHECK(alloc.bitmap_physical() == block_base);
    ASTIA_CHECK(bitmap_bytes(alloc) <= block_size);
    ASTIA_CHECK(alloc.available_frames() == 0);

    memory_map too_small;

    too_small.add(block_base, frame_size, memory_type::usable);

    frame_allocator rejected;

    rejected.init(too_small);

    ASTIA_CHECK(!rejected.initialized());
}
