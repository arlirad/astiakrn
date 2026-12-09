#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "arena.hpp"
#include "test.hpp"

namespace {
    using astia::operator""_mib;
    using astia::mm::heap::alloc;
    using astia::mm::heap::free;

    constexpr astia::usz region_bytes = 1_mib;
    alignas(64) astia::u8 region[region_bytes];

    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    void initialize() {
        static bool ready = false;
        if (ready)
            return;

        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        astia::mm::heap::configure(region, sizeof(region), fake_map);

        ASTIA_CHECK(astia::mm::heap::init());
        ASTIA_CHECK(astia::mm::heap::ready());

        ready = true;
    }

    void free_all(void** values, astia::usz count) {
        for (astia::usz i = 0; i < count; ++i) {
            free(values[i]);

            values[i] = nullptr;
        }
    }
} // namespace

ASTIA_TEST(heap_slab_round_trip) {
    initialize();

    auto first = alloc(32);

    ASTIA_CHECK(first);
    ASTIA_CHECK((reinterpret_cast<astia::usz>(first.value) % 16) == 0);

    free(first.value);

    auto second = alloc(32);

    ASTIA_CHECK(second);
    ASTIA_CHECK(astia::mm::heap::used() == 32);

    free(second.value);

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_covers_every_class) {
    initialize();

    const astia::usz sizes[] = {16, 32, 48, 96, 176, 192, 256, 272, 288};
    void*            values[9]{};

    for (astia::usz i = 0; i < 9; ++i) {
        auto value = alloc(sizes[i]);

        ASTIA_CHECK(value);
        ASTIA_CHECK((reinterpret_cast<astia::usz>(value.value) % 16) == 0);

        values[i] = value.value;
    }

    free_all(values, 9);

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_rounds_size_boundaries) {
    initialize();

    const astia::usz sizes[] = {1,  16, 17,  32,  33,  48,  49,  64,  65,  80,  81,
                                96, 97, 176, 177, 192, 193, 256, 257, 272, 273, 288};
    void*            values[22]{};

    for (astia::usz i = 0; i < 22; ++i) {
        auto value = alloc(sizes[i]);

        ASTIA_CHECK(value);

        values[i] = value.value;
    }

    free_all(values, 22);

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_carves_more_than_one_slab) {
    initialize();

    void* values[3000]{};

    for (astia::usz i = 0; i < 3000; ++i) {
        auto value = alloc(32);

        ASTIA_CHECK(value);

        values[i] = value.value;
    }

    ASTIA_CHECK(astia::mm::heap::used() == 3000 * 32);

    free_all(values, 3000);

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_ignores_double_and_foreign_frees) {
    initialize();

    int on_stack = 0;

    free(&on_stack);

    auto value = alloc(48);

    ASTIA_CHECK(value);

    free(value.value);
    free(value.value); // double free: ignored

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_falls_back_to_large_blocks) {
    initialize();

    auto small  = alloc(288);
    auto medium = alloc(512);
    auto large  = alloc(4096);

    ASTIA_CHECK(small);
    ASTIA_CHECK(medium);
    ASTIA_CHECK(large);

    free(small.value);
    free(medium.value);
    free(large.value);

    ASTIA_CHECK(astia::mm::heap::used() == 0);
}

ASTIA_TEST(heap_slab_oom_is_an_error) {
    initialize();

    auto value = alloc(region_bytes * 4);

    ASTIA_CHECK(!value);
    ASTIA_CHECK(value.error == astia::error_t::enomem);
}

ASTIA_TEST(heap_large_free_list_serves_and_reuses_blocks) {
    initialize();

    const astia::usz before = astia::mm::heap::used();

    void* values[128]{};

    for (astia::usz i = 0; i < 128; ++i) {
        auto value = alloc(1024);

        ASTIA_CHECK(value);
        ASTIA_CHECK(value.value != nullptr);

        values[i] = value.value;
    }

    // Every live allocation must be distinct.
    for (astia::usz i = 0; i < 128; ++i) {
        for (astia::usz j = i + 1; j < 128; ++j) {
            ASTIA_CHECK(values[i] != values[j]);
        }
    }

    // Free in reverse order: the free list coalesces back into one run.
    for (astia::usz i = 128; i != 0; --i) {
        free(values[i - 1]);
    }

    ASTIA_CHECK(astia::mm::heap::used() == before);

    // A freed block is reused before any fresh run is carved.
    auto first = alloc(2048);

    ASTIA_CHECK(first);

    free(first.value);

    auto reused = alloc(1024);

    ASTIA_CHECK(reused);
    ASTIA_CHECK(reused.value == first.value);

    free(reused.value);

    ASTIA_CHECK(astia::mm::heap::used() == before);
}
