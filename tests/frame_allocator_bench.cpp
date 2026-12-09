// Manual host benchmark for the physical frame allocators.  Not part of
// CTest: the build keeps the targets, but the tests are disabled so CI does
// not spend minutes on them.  The same source builds twice:
//
//   astia_frame_allocator_bench  the shipping bitmap allocator
//   astia_buddy_frame_bench      the lock-free buddy prototype
//
// The benchmark maps the shared host arena at a low address (ARENA_BASE in
// tests/CMakeLists.txt), then exercises a fresh allocator directly.  It
// prints CSV on stdout, with the allocator name as the workload prefix:
//
//   workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec
//
// Every row is the median of several repeats.  Run them directly:
//   setarch -R build-buddy/tests/astia_frame_allocator_bench
//   setarch -R build-buddy/tests/astia_buddy_frame_bench

#if defined(ASTIA_BENCH_BUDDY)
#include <astia/mm/buddy_frame_allocator.hpp>
#define ASTIA_BENCH_NAME "buddy"
#else
#include <astia/mm/frame_allocator.hpp>
#define ASTIA_BENCH_NAME "bitmap"
#endif

#include "arena.hpp"
#include "test.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {
    using clock_type = std::chrono::steady_clock;

#if defined(ASTIA_BENCH_BUDDY)
    using allocator_type = astia::mm::buddy_frame_allocator;
#else
    using allocator_type = astia::mm::frame_allocator;
#endif
    using astia::mm::frame_flags;
    using astia::mm::memory_map;
    using astia::mm::memory_type;

    constexpr unsigned repeats = 5;

    allocator_type allocator;
    astia::usz     initial_free;

    [[noreturn]] void fail(const char* what) {
        std::fprintf(stderr, "frame_allocator_bench: %s\n", what);
        std::abort();
    }

    void initialize_allocator() {
        // The linker window follows ASTIA_BENCH_ARENA_BASE: the bitmap parks
        // right past __kernel_end.
        astia_test::map_arena_at(ASTIA_BENCH_ARENA_BASE, astia_test::arena_size);

        memory_map map;

        map.add(ASTIA_BENCH_ARENA_BASE, astia_test::arena_size, memory_type::usable);

        const auto result = allocator.init(map);

        if (!result.ok()) {
            std::printf("frame_allocator_bench: init failed: %s\n",
                        allocator_type::init_error_text(result.error));
            std::abort();
        }

        initial_free = allocator.available_frames();

        if (initial_free == 0)
            fail("arena has no free frames");
    }

    void ensure_balanced() {
        if (allocator.available_frames() != initial_free)
            fail("allocator is not back to its initial free count");
    }

    double elapsed_ns(clock_type::time_point begin, clock_type::time_point end) {
        return static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
    }

    double median_of(std::vector<double> samples) {
        std::sort(samples.begin(), samples.end());

        return samples[samples.size() / 2];
    }

    void print_row(const char* workload, astia::usz size, unsigned threads,
                   astia::usz ops, double total_ns) {
        const double per_op  = ops == 0 ? 0.0 : total_ns / static_cast<double>(ops);
        const double ops_sec = total_ns == 0 ? 0.0 : ops * 1e9 / total_ns;

        std::printf("%s/%s,%zu,%u,%zu,%.0f,%.2f,%.0f\n", ASTIA_BENCH_NAME, workload, size,
                    threads, ops, total_ns, per_op, ops_sec);
    }

    template <typename Body>
    double median_ns(Body body, unsigned count = repeats) {
        std::vector<double> samples;

        samples.reserve(count);

        for (unsigned i = 0; i < count; ++i) {
            const auto begin = clock_type::now();

            body();

            const auto end = clock_type::now();

            samples.push_back(elapsed_ns(begin, end));
        }

        return median_of(std::move(samples));
    }

    void churn(astia::usz count, astia::usz ops, frame_flags flags = frame_flags::none) {
        for (astia::usz i = 0; i < ops; ++i) {
            const astia::u64 frame = allocator.alloc(count, flags);

            if (frame == allocator_type::invalid_frame)
                fail("alloc failed during churn");

            allocator.release(frame, count);
        }
    }

    std::vector<astia::u64> fill_all(astia::usz count = 1) {
        std::vector<astia::u64> frames;

        frames.reserve(allocator.total_frames());

        for (;;) {
            const astia::u64 frame = allocator.alloc(count);

            if (frame == allocator_type::invalid_frame)
                break;

            frames.push_back(frame);
        }

        return frames;
    }

    void release_all(const std::vector<astia::u64>& frames, astia::usz count = 1) {
        for (const astia::u64 frame : frames)
            allocator.release(frame, count);
    }

    // alloc(count) + release(count), back to back.
    void run_churn() {
        const astia::usz counts[] = {1, 2, 4, 8, 16, 32, 64, 128, 256};

        for (const astia::usz count : counts) {
            const astia::usz ops = count <= 8 ? 200000 : count <= 64 ? 50000 : 5000;

            const double ns = median_ns([&] { churn(count, ops); });

            print_row("churn", count, 1, ops, ns);

            ensure_balanced();
        }
    }

    // Same path with the zeroed flag, so the clearing cost is visible next to
    // the plain churn rows.
    void run_zeroed() {
        const astia::usz counts[] = {1, 4, 16, 64};

        for (const astia::usz count : counts) {
            const astia::usz ops = count == 1 ? 100000 : count == 4 ? 50000 : 5000;

            const double ns = median_ns([&] { churn(count, ops, frame_flags::zeroed); });

            print_row("zeroed", count, 1, ops, ns);

            ensure_balanced();
        }
    }

    // Exhaust the allocator, then give it all back.
    void run_fill_drain() {
        std::vector<double> alloc_samples;
        std::vector<double> release_samples;
        astia::usz          count = 0;

        for (unsigned repeat = 0; repeat < repeats; ++repeat) {
            const auto alloc_begin = clock_type::now();

            const std::vector<astia::u64> frames = fill_all();

            const auto alloc_end = clock_type::now();

            count = frames.size();

            if (allocator.available_frames() != 0)
                fail("allocator not exhausted after fill");

            const auto release_begin = clock_type::now();

            release_all(frames);

            const auto release_end = clock_type::now();

            alloc_samples.push_back(elapsed_ns(alloc_begin, alloc_end));
            release_samples.push_back(elapsed_ns(release_begin, release_end));

            ensure_balanced();
        }

        print_row("fill_alloc", 1, 1, count, median_of(alloc_samples));
        print_row("fill_release", 1, 1, count, median_of(release_samples));

        // Chunked variant: contiguous multi-frame allocations until the pool
        // can no longer satisfy a whole chunk.
        constexpr astia::usz chunk = 16;

        std::vector<double> chunk_samples;
        astia::usz          chunks = 0;

        for (unsigned repeat = 0; repeat < repeats; ++repeat) {
            const auto begin = clock_type::now();

            const std::vector<astia::u64> frames = fill_all(chunk);

            const auto end = clock_type::now();

            chunks = frames.size();
            chunk_samples.push_back(elapsed_ns(begin, end));

            release_all(frames, chunk);

            ensure_balanced();
        }

        print_row("chunk_alloc", chunk, 1, chunks, median_of(chunk_samples));
    }

    // Churn one frame at several occupancy watermarks: the delta between rows
    // is the cost of scanning the extra used frames, which is the allocator's
    // scaling property.
    void run_watermarks() {
        const astia::usz marks[] = {0, initial_free / 4, initial_free / 2,
                                    3 * initial_free / 4, initial_free - 1};

        std::vector<astia::u64> held;

        for (const astia::usz mark : marks) {
            while (held.size() < mark) {
                const astia::u64 frame = allocator.alloc();

                if (frame == allocator_type::invalid_frame)
                    fail("watermark setup ran out of frames");

                held.push_back(frame);
            }

            constexpr astia::usz ops = 50000;

            const double ns = median_ns([&] { churn(1, ops); });

            print_row("watermark_churn", mark, 1, ops, ns);

            release_all(held);
            held.clear();

            ensure_balanced();
        }
    }

    // Free every other frame, then allocate them all back: no bitmap word is
    // all-used or all-free, so the first-fit scan tests bit by bit and walks
    // further on every allocation.
    void run_fragmented() {
        std::vector<double> samples;
        astia::usz          freed = 0;

        for (unsigned repeat = 0; repeat < repeats; ++repeat) {
            const std::vector<astia::u64> frames = fill_all();

            for (astia::usz i = 0; i < frames.size(); i += 2)
                allocator.release(frames[i]);

            freed = (frames.size() + 1) / 2;

            std::vector<astia::u64> reallocated;

            reallocated.reserve(freed);

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < freed; ++i) {
                const astia::u64 frame = allocator.alloc();

                if (frame == allocator_type::invalid_frame)
                    fail("fragmented alloc failed");

                reallocated.push_back(frame);
            }

            const auto end = clock_type::now();

            samples.push_back(elapsed_ns(begin, end));

            release_all(frames);
            ensure_balanced();
        }

        print_row("fragmented_alloc", 1, 1, freed, median_of(samples));
    }

    // Bulk release of a known contiguous block.
    void run_release_range() {
        const astia::usz counts[] = {64, 256, 1024};

        for (const astia::usz count : counts) {
            std::vector<double> samples;

            for (unsigned repeat = 0; repeat < repeats; ++repeat) {
                const astia::u64 base = allocator.alloc(count);

                if (base == allocator_type::invalid_frame)
                    fail("release_range setup failed");

                const auto begin = clock_type::now();

                allocator.release_range(base, count * allocator_type::frame_size);

                const auto end = clock_type::now();

                samples.push_back(elapsed_ns(begin, end));

                ensure_balanced();
            }

            print_row("release_range", count, 1, count, median_of(samples));
        }
    }

    // The bitmap sits behind one global spinlock; this shows how the churn
    // path scales (or does not) with threads.
    void run_threads() {
        for (const unsigned threads : {2u, 4u, 8u}) {
            constexpr astia::usz per_thread = 100000;

            const double ns = median_ns(
                [&] {
                    std::vector<std::thread> workers;

                    workers.reserve(threads);

                    for (unsigned i = 0; i < threads; ++i)
                        workers.emplace_back([] { churn(1, per_thread); });

                    for (auto& worker : workers)
                        worker.join();
                },
                3);

            print_row("mt_churn", 1, threads, threads * per_thread, ns);

            ensure_balanced();
        }
    }
} // namespace

ASTIA_TEST(frame_allocator_bench) {
    initialize_allocator();

    std::printf("workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec\n");

    run_churn();
    run_zeroed();
    run_fill_drain();
    run_watermarks();
    run_fragmented();
    run_release_range();
    run_threads();
}
