#include "../src/mm/heap/slab_allocator.hpp"
#include "support/test.hpp"

#include <atomic>
#include <thread>

// carve() must never initialize a slab from a window that reset() or
// initialize() replaced under it: the generation counter rejects that
// interleaving and the base bound rejects a torn (zero base, old end) read.
namespace {
    using astia::mm::heap::detail::slab_allocator;

    alignas(astia::mm::heap::detail::slab_bytes) astia::u8 arena[1 << 20];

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

    astia::mm::heap::detail::slab_allocator* hook_target = nullptr;

    void inject_reset() {
        hook_target->reset();
        hook_target->initialize(arena, sizeof arena);
    }

    ASTIA_TEST(heap_slab_does_not_publish_a_slab_from_a_stale_window) {
        using astia::mm::heap::detail::slab_carve_test_hook;

        slab_allocator slabs;

        slabs.initialize(arena, sizeof arena);

        hook_target          = &slabs;
        slab_carve_test_hook = &inject_reset;

        astia::u8* out = nullptr;

        const bool allocated = slabs.alloc(32, out);

        slab_carve_test_hook = nullptr;
        hook_target          = nullptr;

        // A reset between carve and publication must fail the allocation
        // instead of publishing a slab from the old window.
        ASTIA_CHECK(!allocated);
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

            // contains() is itself racy while reset() clears the window, so
            // only the memory range is asserted here; the stale-window
            // publication is pinned deterministically by the hook test.
            if (slabs.alloc(32, out) &&
                (out == nullptr || out < arena || out >= arena + sizeof arena))
                failed.store(true, std::memory_order_release);
        }

        resetter.join();

        ASTIA_CHECK(!failed.load(std::memory_order_acquire));
    }
} // namespace
