// Manual host benchmark for arch::page_map.  Not part of CTest: the build
// keeps the target, but the test is disabled so CI does not spend minutes on
// it.
//
// Page tables come from the kernel frame allocator, so the benchmark maps the
// shared host arena and points that allocator at it first.  TLB shootdowns
// are not modelled on host (astia_host_tlb_invalidate stays undefined), so
// the rows measure the page-table software path only.
//
// It prints CSV on stdout:
//
//   workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec
//
// Every row is the median of several repeats.  Run it directly:
//   setarch -R build/tests/astia_page_map_bench

#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "arena.hpp"
#include "test.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {
    using clock_type = std::chrono::steady_clock;

    using astia::arch::page_flags;
    using astia::arch::page_map;

    constexpr page_flags rw = page_flags::present | page_flags::writable;
    constexpr page_flags ro = page_flags::present;

    constexpr astia::usz frame_size      = 4096;
    constexpr astia::usz repeats         = 5;
    constexpr astia::usz thread_repeats  = 3;
    constexpr astia::usz pages_per_pt    = 512;
    constexpr astia::usz pages_per_bench = 4096;

    // The user half, well below arch::kernel_base.
    constexpr astia::u64 user_window = 0x10000000;

    astia::usz initial_free;

    void initialize_world() {
        astia_test::map_arena();

        static bool ready = false;
        if (ready)
            return;

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        initial_free = astia::mm::kernel_frames().available_frames();
        ready        = true;
    }

    void ensure_balanced() {
        const astia::usz free = astia::mm::kernel_frames().available_frames();
        if (free != initial_free) {
            std::fprintf(stderr,
                         "page_map_bench: frames leaked: %zu free, expected %zu\n",
                         static_cast<size_t>(free), static_cast<size_t>(initial_free));
            std::abort();
        }
    }

    [[noreturn]] void fail(const char* what) {
        std::fprintf(stderr, "page_map_bench: %s\n", what);
        std::abort();
    }

    // Any aligned "physical" address inside the arena.  Leaf frames are never
    // dereferenced by page_map, so reusing them keeps the arena demand flat.
    astia::paddr_t phys(astia::usz index) {
        const astia::usz frames = astia_test::arena_size / frame_size;

        return astia_test::arena_base + (index % frames) * frame_size;
    }

    double elapsed_ns(clock_type::time_point begin, clock_type::time_point end) {
        return static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
    }

    double median_of(std::vector<double> samples) {
        std::sort(samples.begin(), samples.end());

        return samples[samples.size() / 2];
    }

    // Each body returns the nanoseconds of the section it wants measured;
    // setup and teardown stay outside the samples.
    template <typename Body>
    double median_ns(Body body, unsigned count = repeats) {
        std::vector<double> samples;

        samples.reserve(count);

        for (unsigned i = 0; i < count; ++i) {
            samples.push_back(body());
        }

        return median_of(std::move(samples));
    }

    void print_row(const char* workload, astia::usz size, unsigned threads,
                   astia::usz ops, double total_ns) {
        const double per_op  = ops == 0 ? 0.0 : total_ns / static_cast<double>(ops);
        const double ops_sec = total_ns == 0 ? 0.0 : ops * 1e9 / total_ns;

        std::printf("%s,%zu,%u,%zu,%.0f,%.2f,%.0f\n", workload, size, threads, ops,
                    total_ns, per_op, ops_sec);
    }

    // Mapping a fresh 16 MiB range: new PTs every 2 MiB, new PD/PDPT/PML4
    // entries along the way.
    void run_map_fresh() {
        const double ns = median_ns([&] {
            page_map map = page_map::create();

            if (!map.valid())
                fail("create failed");

            bool ok = true;

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < pages_per_bench; ++i) {
                ok &= map.map_4k(user_window + i * frame_size, phys(i), rw);
            }

            const auto end = clock_type::now();

            if (!ok)
                fail("map_fresh failed");

            return elapsed_ns(begin, end);
        });

        print_row("map_fresh", 1, 1, pages_per_bench, ns);
    }

    // Overwriting present PTEs: the whole hierarchy already exists, so this is
    // the pure leaf path (including the cached-translation bookkeeping).
    void run_map_overwrite() {
        page_map map = page_map::create();

        if (!map.valid())
            fail("create failed");

        for (astia::usz i = 0; i < pages_per_pt; ++i) {
            if (!map.map_4k(user_window + i * frame_size, phys(i), rw))
                fail("populate failed");
        }

        const double ns = median_ns([&] {
            bool ok = true;

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < pages_per_pt; ++i) {
                ok &=
                    map.map_4k(user_window + i * frame_size, phys(i + pages_per_pt), rw);
            }

            const auto end = clock_type::now();

            if (!ok)
                fail("map_overwrite failed");

            return elapsed_ns(begin, end);
        });

        print_row("map_overwrite", 1, 1, pages_per_pt, ns);
    }

    // Clearing leaves, then tearing the last PT/PD/PDPT entry down on the
    // final unmap.
    void run_unmap() {
        const double ns = median_ns([&] {
            page_map map = page_map::create();

            if (!map.valid())
                fail("create failed");

            for (astia::usz i = 0; i < pages_per_pt; ++i) {
                if (!map.map_4k(user_window + i * frame_size, phys(i), rw))
                    fail("populate failed");
            }

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < pages_per_pt; ++i) {
                if (!map.unmap(user_window + i * frame_size))
                    fail("unmap failed");
            }

            const auto end = clock_type::now();

            return elapsed_ns(begin, end);
        });

        print_row("unmap", 1, 1, pages_per_pt, ns);
    }

    // Rewriting the flags of present PTEs.
    void run_protect() {
        page_map map = page_map::create();

        if (!map.valid())
            fail("create failed");

        for (astia::usz i = 0; i < pages_per_pt; ++i) {
            if (!map.map_4k(user_window + i * frame_size, phys(i), rw))
                fail("populate failed");
        }

        const double ns = median_ns([&] {
            bool ok = true;

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < pages_per_pt; ++i) {
                ok &=
                    map.protect_4k(user_window + i * frame_size, (i & 1) != 0 ? rw : ro);
            }

            const auto end = clock_type::now();

            if (!ok)
                fail("protect failed");

            return elapsed_ns(begin, end);
        });

        print_row("protect", 1, 1, pages_per_pt, ns);
    }

    // Read-only walk (translate takes no lock today).
    void run_translate() {
        page_map map = page_map::create();

        if (!map.valid())
            fail("create failed");

        for (astia::usz i = 0; i < pages_per_pt; ++i) {
            if (!map.map_4k(user_window + i * frame_size, phys(i), rw))
                fail("populate failed");
        }

        const double ns = median_ns([&] {
            astia::usz mismatches = 0;

            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < pages_per_pt; ++i) {
                if (map.translate(user_window + i * frame_size) != phys(i))
                    ++mismatches;
            }

            const auto end = clock_type::now();

            if (mismatches != 0)
                fail("translate returned the wrong frame");

            return elapsed_ns(begin, end);
        });

        print_row("translate", 1, 1, pages_per_pt, ns);
    }

    // Populating a new kernel-half PML4 slot walks every child of the parent
    // and copies the entry into each, under kernel_slot_lock.  The row's size
    // is the child count.
    void run_kernel_publish() {
        const astia::usz counts[] = {0, 16, 64, 256};

        for (const astia::usz count : counts) {
            const double ns = median_ns([&] {
                page_map parent = page_map::create();

                if (!parent.valid())
                    fail("create failed");

                std::vector<page_map> children;

                children.reserve(count);

                for (astia::usz i = 0; i < count; ++i) {
                    children.push_back(page_map::create(&parent));
                }

                const auto begin = clock_type::now();

                const bool ok = parent.map_4k(astia::arch::kernel_base, phys(0), rw);

                const auto end = clock_type::now();

                if (!ok)
                    fail("kernel publish failed");

                return elapsed_ns(begin, end);
            });

            print_row("kernel_publish", count, 1, 1, ns);
        }
    }

    // Create + destroy of an empty address space.
    void run_create_destroy() {
        constexpr astia::usz ops = 512;

        const double ns = median_ns([&] {
            const auto begin = clock_type::now();

            for (astia::usz i = 0; i < ops; ++i) {
                page_map map = page_map::create();

                if (!map.valid())
                    fail("create failed");
            }

            const auto end = clock_type::now();

            return elapsed_ns(begin, end);
        });

        print_row("create_destroy", 1, 1, ops, ns);
    }

    // All threads map disjoint pages, so any slowdown is lock contention:
    // one shared page_map (same address space) versus one map per thread
    // (different address spaces, same global kernel_slot_lock).
    void run_threads(bool same_map) {
        constexpr astia::usz per_thread = 1024;

        for (const unsigned threads : {1u, 2u, 4u, 8u}) {
            const double ns = median_ns(
                [&] {
                    page_map              shared = page_map::create();
                    std::vector<page_map> maps;

                    if (!same_map) {
                        maps.reserve(threads);

                        for (unsigned t = 0; t < threads; ++t) {
                            maps.push_back(page_map::create());
                        }
                    }

                    std::atomic<bool>        go{false};
                    std::vector<std::thread> workers;

                    workers.reserve(threads);

                    for (unsigned t = 0; t < threads; ++t) {
                        workers.emplace_back([&, t] {
                            page_map& map = same_map ? shared : maps[t];

                            while (!go.load(std::memory_order_acquire)) {
                            }

                            for (astia::usz i = 0; i < per_thread; ++i) {
                                const astia::usz index = t * per_thread + i;

                                map.map_4k(user_window + index * frame_size, phys(index),
                                           rw);
                            }
                        });
                    }

                    const auto begin = clock_type::now();

                    go.store(true, std::memory_order_release);

                    for (auto& worker : workers) {
                        worker.join();
                    }

                    const auto end = clock_type::now();

                    return elapsed_ns(begin, end);
                },
                thread_repeats);

            print_row(same_map ? "mt_map_same" : "mt_map_distinct", 1, threads,
                      threads * per_thread, ns);
        }
    }
} // namespace

ASTIA_TEST(page_map_bench) {
    initialize_world();

    std::printf("workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec\n");

    run_map_fresh();
    run_map_overwrite();
    run_unmap();
    run_protect();
    run_translate();
    run_create_destroy();
    run_threads(true);
    run_threads(false);

    // Everything above maps the user half, which a map's destructor returns.
    ensure_balanced();

    // Last on purpose: mapping the kernel half allocates tables that belong
    // to the kernel map and outlive the page_map that created them.
    run_kernel_publish();
}
