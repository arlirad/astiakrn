#include <astia/fs/path_index.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "arena.hpp"
#include "test.hpp"

using astia::operator""_kib;

namespace {
    alignas(16) astia::u8 path_index_test_heap_storage[256_kib];

    bool no_mapping(astia::u64, astia::u64) {
        return true;
    }

    void initialize_runtime() {
        static bool initialized = false;
        if (initialized)
            return;

        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(path_index_test_heap_storage,
                                   sizeof path_index_test_heap_storage, no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());

        initialized = true;
    }
} // namespace

ASTIA_TEST(path_index_scopes_names_by_prefix) {
    initialize_runtime();

    astia::fs::path_index index;

    ASTIA_CHECK(index.insert(1, "child", 5, 11));
    ASTIA_CHECK(index.insert(2, "child", 5, 22));

    astia::u32 value = 0;

    ASTIA_CHECK(index.find(1, "child", 5, value));
    ASTIA_CHECK(value == 11);
    ASTIA_CHECK(index.find(2, "child", 5, value));
    ASTIA_CHECK(value == 22);
    // Equal names under different parents are different keys.
    ASTIA_CHECK(!index.find(3, "child", 5, value));

    ASTIA_CHECK(index.erase(3, "child", 5) == false);
    ASTIA_CHECK(index.erase(1, "child", 5));
    ASTIA_CHECK(!index.find(1, "child", 5, value));
    ASTIA_CHECK(index.find(2, "child", 5, value));
}

ASTIA_TEST(path_index_survives_growth) {
    initialize_runtime();

    astia::fs::path_index index;

    constexpr astia::u32 count = 512;

    // Repeating one name under many prefixes forces probe chains full of
    // equal names while the index grows through several rehashes.
    for (astia::u32 prefix = 0; prefix < count; ++prefix) {
        ASTIA_CHECK(index.insert(prefix, "same-name", 9, prefix + 1));
    }

    for (astia::u32 prefix = 0; prefix < count; ++prefix) {
        astia::u32 value = 0;

        ASTIA_CHECK(index.find(prefix, "same-name", 9, value));
        ASTIA_CHECK(value == prefix + 1);
    }

    astia::u32 value = 0;

    ASTIA_CHECK(!index.find(count, "same-name", 9, value));
}
