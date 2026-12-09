#include "arena.hpp"
#include "test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../src/fs/filesystems/tmpfs/tmpfs.hpp"

#include <cstring>
using astia::operator""_kib;

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    alignas(16) astia::u8 pivot_heap_storage[256_kib];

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
        astia::mm::heap::configure(pivot_heap_storage, sizeof pivot_heap_storage,
                                   no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());

        initialized = true;
    }

    void initialize_filesystem() {
        initialize_runtime();

        static bool initialized = false;
        if (initialized)
            return;

        ASTIA_CHECK(astia::fs::init());

        initialized = true;
    }

    astia::fs::creation_attributes directory_attributes() {
        astia::fs::creation_attributes attributes{};

        attributes.permissions = astia::fs::file_permissions{0755};

        return attributes;
    }
} // namespace

ASTIA_TEST(fs_pivot_root_moves_the_old_root_below_put_old) {
    initialize_filesystem();

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/pivot-new", directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/pivot-new") == 0);

    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/pivot-new/old-root",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/pivot-new/new-only",
                                               directory_attributes()) == 0);

    // A mount on the old root follows the root below put_old.
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/pivot-old-mount",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/pivot-old-mount") == 0);

    // A mount already inside the new root is rebased onto it.
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/pivot-new/inner",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/pivot-new/inner") == 0);

    ASTIA_CHECK(astia::fs::pivot_root_type("/tmp/pivot-new", "/tmp/pivot-new/old-root") ==
                0);

    ASTIA_CHECK(astia::fs::node_type_sync("/") == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/new-only") == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/inner") == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/old-root") == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/old-root/tmp/pivot-old-mount") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/old-root/tmp/pivot-new") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/pivot-new") ==
                astia::fs::directory_unknown);

    ASTIA_CHECK(astia::fs::unmount_type("/inner") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/old-root/tmp/pivot-old-mount") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/old-root/tmp") == 0);
}

ASTIA_TEST(fs_pivot_root_validates_its_arguments) {
    initialize_filesystem();

    // The root itself cannot be pivoted onto and put_old must be below the
    // new root.
    ASTIA_CHECK(astia::fs::pivot_root_type("/", "/old") == -EINVAL);
    ASTIA_CHECK(astia::fs::pivot_root_type("/tmp", "/tmp") == -EINVAL);

    // new_root must be an existing mount point.
    ASTIA_CHECK(astia::fs::pivot_root_type("/pivot-missing", "/pivot-missing/old") ==
                -ENOENT);
}
