// Contiguous-allocation sweep over the frame-allocator buddy free lists.
//
// The ppc64 port used to publish only the first 64 MiB of RAM to the frame
// allocator (the early identity window).  A pool that small disappears into
// boot allocations, and a mid-size contiguous run - the exec loader asks for
// one run per ELF segment - then fails with ENOMEM while plenty of isolated
// frames are still free.  This test measures the sweep on a 64 MiB pool and
// on a 1 GiB pool after the same absolute fragmentation workload:
//
//   * 64 MiB: the whole pool is a checkerboard of isolated free frames, so
//     the first non-trivial contiguous size fails.
//   * 1 GiB: the same 64 MiB is checkerboarded, the rest of the pool is
//     untouched, so every size up to 256 pages succeeds.
//
// The report prints the first failing size together with the per-order free
// block counts at that moment.
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/memory_map.hpp>

#include "arena.hpp"
#include "test.hpp"

#include <cstdio>
#include <vector>

namespace {
    using astia::mm::allocator;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    constexpr astia::usz max_sweep_pages    = 256;
    constexpr astia::usz max_tracked_orders = 24;

    constexpr astia::u64 pool_64mib = 64ull * 1024 * 1024;
    constexpr astia::u64 pool_1gib  = 1024ull * 1024 * 1024;

    struct sweep_report {
        astia::usz first_failure = 0; ///< 0 when every size succeeded.
        astia::usz free_frames   = 0;
        unsigned   largest_order = 0;
        unsigned   orders        = 0;
        astia::usz blocks[max_tracked_orders]{};
    };

    void init_pool(allocator& alloc, astia::u64 bytes) {
        // The arena backs the allocator metadata; frames themselves are only
        // ever addressed, never touched by this test, so a simulated pool may
        // be larger than the mapped window.
        astia_test::map_arena();

        memory_map map;

        map.add(astia_test::arena_base, bytes, memory_type::usable);

        alloc.init(map);
    }

    /// Snapshot the free lists.  Returns sum(blocks(order) << order), which
    /// must equal available_frames() when the bookkeeping is consistent.
    astia::usz snapshot(allocator& alloc, sweep_report& report) {
        report.free_frames   = alloc.available_frames();
        report.largest_order = alloc.largest_free_order();
        report.orders        = alloc.max_order() + 1;

        if (report.orders > max_tracked_orders)
            report.orders = max_tracked_orders;

        astia::usz accounted = 0;

        for (unsigned order = 0; order < report.orders; ++order) {
            report.blocks[order] = alloc.free_blocks(order);
            accounted += report.blocks[order] << order;
        }

        return accounted;
    }

    sweep_report sweep(allocator& alloc) {
        sweep_report report;

        for (astia::usz pages = 1; pages <= max_sweep_pages; ++pages) {
            const astia::u64 frame = alloc.alloc(pages);

            if (frame == allocator::invalid_frame) {
                report.first_failure = pages;

                (void) snapshot(alloc, report);

                return report;
            }

            ASTIA_CHECK(frame % allocator::frame_size == 0);

            alloc.release(frame, pages);
        }

        (void) snapshot(alloc, report);

        return report;
    }

    void print(const char* label, const sweep_report& report) {
        std::printf("    %s: first-failure=%llu free-frames=%llu largest-order=%u\n",
                    label, static_cast<unsigned long long>(report.first_failure),
                    static_cast<unsigned long long>(report.free_frames),
                    report.largest_order);

        for (unsigned order = 0; order < report.orders; ++order) {
            if (report.blocks[order] == 0)
                continue;

            std::printf("      order %2u: %llu block(s)\n", order,
                        static_cast<unsigned long long>(report.blocks[order]));
        }
    }

    /// Take `frames` single frames from the pool and return every other one.
    /// The result is the free-list pattern a long boot leaves behind: isolated
    /// frames whose buddies are still allocated.
    astia::usz checkerboard(allocator& alloc, astia::usz frames) {
        std::vector<astia::u64> held;

        held.reserve(frames);

        for (astia::usz index = 0; index < frames; ++index) {
            const astia::u64 frame = alloc.alloc(1);

            if (frame == allocator::invalid_frame)
                break;

            held.push_back(frame);
        }

        for (astia::usz index = 0; index < held.size(); index += 2) {
            alloc.release(held[index], 1);
        }

        return held.size();
    }
} // namespace

ASTIA_TEST(buddy_pool_is_the_published_extent) {
    allocator short_pool;
    allocator full_pool;

    init_pool(short_pool, pool_64mib);
    init_pool(full_pool, pool_1gib);

    const astia::usz frame = allocator::frame_size;

    const astia::usz short_metadata_frames =
        (short_pool.metadata_size() + frame - 1) / frame;
    const astia::usz full_metadata_frames =
        (full_pool.metadata_size() + frame - 1) / frame;

    ASTIA_CHECK(short_pool.initialized());
    ASTIA_CHECK(full_pool.initialized());

    ASTIA_CHECK(short_pool.total_frames() ==
                (astia_test::arena_base + pool_64mib) / frame);
    ASTIA_CHECK(full_pool.total_frames() == (astia_test::arena_base + pool_1gib) / frame);

    // Usable extent minus the (fake) kernel image and the metadata blob.
    ASTIA_CHECK(short_pool.available_frames() ==
                pool_64mib / frame - astia_test::kernel_image_size / frame -
                    short_metadata_frames);
    ASTIA_CHECK(full_pool.available_frames() ==
                pool_1gib / frame - astia_test::kernel_image_size / frame -
                    full_metadata_frames);

    std::printf("    pool: 64 MiB -> %llu frames (%llu MiB), "
                "1 GiB -> %llu frames (%llu MiB)\n",
                static_cast<unsigned long long>(short_pool.available_frames()),
                static_cast<unsigned long long>(short_pool.available_frames() * frame /
                                                (1024 * 1024)),
                static_cast<unsigned long long>(full_pool.available_frames()),
                static_cast<unsigned long long>(full_pool.available_frames() * frame /
                                                (1024 * 1024)));
}

ASTIA_TEST(buddy_contiguous_sweep_after_checkerboard_64mib) {
    allocator alloc;

    init_pool(alloc, pool_64mib);

    // The ppc64 boot had ~40 MiB free after init and handed 32 MiB to the
    // heap; 16k frames covers that and exhausts the pool.
    const astia::usz taken = checkerboard(alloc, 16384);

    ASTIA_CHECK(taken > 0);

    const sweep_report report = sweep(alloc);

    print("64 MiB pool", report);

    // The pool is entirely checkerboarded: no two free frames are buddies.
    ASTIA_CHECK(report.first_failure != 0);
    ASTIA_CHECK(report.first_failure <= max_sweep_pages);

    // The free-list snapshot is exactly the free-frame count.
    astia::usz accounted = 0;

    for (unsigned order = 0; order < report.orders; ++order) {
        accounted += report.blocks[order] << order;
    }

    ASTIA_CHECK(accounted == report.free_frames);
    ASTIA_CHECK(report.blocks[report.largest_order] != 0);

    // The 1 MiB sshd-session segment cannot be served by this pool.
    ASTIA_CHECK(alloc.alloc(256) == allocator::invalid_frame);
}

ASTIA_TEST(buddy_contiguous_sweep_after_checkerboard_1gib) {
    allocator alloc;

    init_pool(alloc, pool_1gib);

    // Same absolute workload as the 64 MiB test: only the first 64 MiB of
    // this pool is fragmented, the rest is still large blocks.
    const astia::usz taken = checkerboard(alloc, 16384);

    ASTIA_CHECK(taken == 16384);

    const sweep_report report = sweep(alloc);

    print("1 GiB pool", report);

    ASTIA_CHECK(report.first_failure == 0);

    // And the sshd-session-sized run is available.
    const astia::u64 segment = alloc.alloc(256);

    ASTIA_CHECK(segment != allocator::invalid_frame);

    alloc.release(segment, 256);
}
