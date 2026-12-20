#include "../src/mm/heap/slab_allocator.hpp"
#include "support/test.hpp"

#include <atomic>
#include <thread>

// carve() must never initialize a slab from a window that reset() or
// initialize() replaced under it: the generation counter rejects that
// interleaving and the base bound rejects a torn (zero base, old end) read.
namespace {
    using astia::mm::heap::detail::slab_allocator;

    alignas(64) astia::u8 arena[1 << 20];

    ASTIA_TEST(heap_slab_alloc_fails_after_reset) {
        slab_allocator slabs;

        slabs.initialize(arena, sizeof arena);

        astia::u8* out = nullptr;

        ASTIA_CHECK(slabs.alloc(32, out));
        ASTIA_CHECK(out != nullptr);

        slabs.reset();

        out = nullptr;

        ASTIA_CHECK(!slabs.alloc(32, out));
        ASTIA_CHECK(out == nullptr);
    }

    ASTIA_TEST(heap_slab_reset_race_never_yields_a_foreign_object) {
        slab_allocator slabs;

        slabs.initialize(arena, sizeof arena);

        std::atomic<bool> stop{false};
        std::atomic<bool> failed{false};

        std::thread resetter([&] {
            for (int i = 0; i < 5000; ++i) {
                slabs.reset();
                slabs.initialize(arena, sizeof arena);
            }

            stop.store(true, std::memory_order_release);
        });

        while (!stop.load(std::memory_order_acquire)) {
            astia::u8* out = nullptr;

            if (slabs.alloc(32, out) &&
                (out == nullptr || out < arena || out >= arena + sizeof arena))
                failed.store(true, std::memory_order_release);
        }

        resetter.join();

        ASTIA_CHECK(!failed.load(std::memory_order_acquire));
    }
} // namespace
