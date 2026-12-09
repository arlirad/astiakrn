// Manual host benchmark for mm::heap.  Not part of CTest: the build keeps the
// target, but the test is disabled so CI does not spend minutes on it.
//
// The benchmark uses the same host arena as the heap tests, then exercises the
// shipping allocator directly.  It prints CSV on stdout:
//
//   workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec
//
// Run it directly:
//   build-tests/tests/astia_heap_bench

#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "arena.hpp"
#include "test.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {
    using astia::operator""_mib;
    using clock_type = std::chrono::steady_clock;

    constexpr astia::usz region_bytes = 7_mib;
    alignas(64) astia::u8 region[region_bytes];

    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    void initialize_heap() {
        astia_test::map_arena();

        static bool ready = false;
        if (ready)
            return;

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        astia::mm::heap::configure(region, sizeof(region), fake_map);

        if (!astia::mm::heap::init()) {
            std::printf("heap_bench: heap init failed\n");
            std::abort();
        }

        ready = true;
    }

    double elapsed_ns(clock_type::time_point begin, clock_type::time_point end) {
        return static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
    }

    void print_row(const char* workload, astia::usz size, unsigned threads,
                   astia::usz ops, double total_ns) {
        const double per_op  = ops == 0 ? 0.0 : total_ns / static_cast<double>(ops);
        const double ops_sec = total_ns == 0 ? 0.0 : ops * 1e9 / total_ns;

        std::printf("%s,%zu,%u,%zu,%.0f,%.2f,%.0f\n", workload, size, threads, ops,
                    total_ns, per_op, ops_sec);
    }

    template <typename Body>
    double median_ns(unsigned repeats, Body body) {
        std::vector<double> samples;

        samples.reserve(repeats);

        for (unsigned i = 0; i < repeats; ++i) {
            const auto begin = clock_type::now();

            body();

            const auto end = clock_type::now();

            samples.push_back(elapsed_ns(begin, end));
        }

        std::sort(samples.begin(), samples.end());

        return samples[samples.size() / 2];
    }

    void churn(astia::usz size, astia::usz ops) {
        for (astia::usz i = 0; i < ops; ++i) {
            auto value = astia::mm::heap::alloc(size);
            if (!value) {
                std::printf("heap_bench: alloc(%zu) failed at %zu\n", size, i);
                std::abort();
            }

            astia::mm::heap::free(value.value);
        }
    }

    void run_churn() {
        const astia::usz sizes[] = {16,  32,  48,  96,   176,  192,  256,
                                    272, 288, 512, 1024, 4096, 8192, 16384};

        for (astia::usz size : sizes) {
            const astia::usz ops = size <= 1024 ? 100000 : 10000;

            const double ns = median_ns(3, [&] { churn(size, ops); });

            print_row("churn", size, 1, ops, ns);
        }
    }

    double median_of(std::vector<double>& samples) {
        std::sort(samples.begin(), samples.end());

        return samples[samples.size() / 2];
    }

    void run_live() {
        struct case_type {
            astia::usz size;
            astia::usz count;
        };

        const case_type cases[] = {
            {32, 1000}, {32, 5000}, {64, 5000}, {256, 5000}, {1024, 3000},
        };

        for (const auto& entry : cases) {
            std::vector<double> alloc_samples;
            std::vector<double> free_samples;

            for (unsigned repeat = 0; repeat < 3; ++repeat) {
                std::vector<void*> values;

                values.reserve(entry.count);

                const auto alloc_begin = clock_type::now();

                for (astia::usz i = 0; i < entry.count; ++i) {
                    auto value = astia::mm::heap::alloc(entry.size);
                    if (!value) {
                        std::printf("heap_bench: live alloc(%zu) failed at %zu\n",
                                    entry.size, i);
                        std::abort();
                    }

                    values.push_back(value.value);
                }

                alloc_samples.push_back(elapsed_ns(alloc_begin, clock_type::now()));

                const auto free_begin = clock_type::now();

                for (astia::usz i = values.size(); i != 0; --i) {
                    astia::mm::heap::free(values[i - 1]);
                }

                free_samples.push_back(elapsed_ns(free_begin, clock_type::now()));
            }

            print_row("live_alloc", entry.size, 1, entry.count, median_of(alloc_samples));
            print_row("live_free", entry.size, 1, entry.count, median_of(free_samples));
        }
    }

    void run_threads() {
        for (unsigned threads : {2u, 4u}) {
            constexpr astia::usz size       = 64;
            constexpr astia::usz per_thread = 50000;

            std::vector<std::thread> workers;

            workers.reserve(threads);

            const auto begin = clock_type::now();

            for (unsigned i = 0; i < threads; ++i) {
                workers.emplace_back([&] { churn(size, per_thread); });
            }

            for (auto& worker : workers) {
                worker.join();
            }

            const auto end = clock_type::now();

            print_row("mt_churn", size, threads, threads * per_thread,
                      elapsed_ns(begin, end));
        }
    }
} // namespace

ASTIA_TEST(heap_bench) {
    initialize_heap();

    std::printf("workload,size,threads,ops,total_ns,ns_per_op,ops_per_sec\n");

    run_churn();
    run_live();
    run_threads();

    if (astia::mm::heap::used() != 0) {
        std::printf("heap_bench: leak: used=%zu after all workloads\n",
                    astia::mm::heap::used());
        std::abort();
    }
}
