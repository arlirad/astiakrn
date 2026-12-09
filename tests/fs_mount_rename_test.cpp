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
    alignas(16) astia::u8 mount_rename_heap_storage[256_kib];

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
        astia::mm::heap::configure(mount_rename_heap_storage,
                                   sizeof mount_rename_heap_storage, no_mapping);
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
        return astia::fs::creation_attributes{astia::fs::default_directory_permissions,
                                              astia::uid_t{}, astia::gid_t{}};
    }

    void prepare_directory(const char* path) {
        (void) astia::fs::unmount_type(path);
        (void) astia::fs::remove_path_sync(path, true);
        ASTIA_CHECK(astia::fs::make_directory_sync(path, directory_attributes()) == 0);
    }

    void prepare_parent(const char* path) {
        (void) astia::fs::remove_path_sync(path, true);
        ASTIA_CHECK(astia::fs::make_directory_sync(path, directory_attributes()) == 0);
    }

    void write_text(const char* path, const char* text) {
        auto file = astia::fs::open_creating_sync(
            path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {});

        ASTIA_CHECK(file);

        const auto length = static_cast<astia::u32>(std::strlen(text));

        ASTIA_CHECK(file->write(text, length, 0) == static_cast<astia::i64>(length));
    }

    bool read_text(const char* path, char* buffer, astia::u32 capacity) {
        auto file = astia::fs::open(path, ASTIA_AIO_O_RDONLY);
        if (!file)
            return false;

        const astia::i64 length = file->read(buffer, capacity - 1, 0);
        if (length < 0)
            return false;

        buffer[length] = '\0';

        return true;
    }

    void remove_tree(const char* path) {
        (void) astia::fs::unmount_type(path);
        (void) astia::fs::remove_path_sync(path, true);
    }
} // namespace

ASTIA_TEST(fs_mount_rename_moves_descendant_mount_to_the_new_path) {
    initialize_filesystem();

    remove_tree("/tmp/mount-rename-parent");
    remove_tree("/tmp/mount-rename-target");

    prepare_parent("/tmp/mount-rename-parent");
    prepare_directory("/tmp/mount-rename-parent/a");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-rename-parent/a") == 0);

    write_text("/tmp/mount-rename-parent/a/leaf", "mounted");

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-rename-parent",
                                            "/tmp/mount-rename-target") == 0);

    char readback[16]{};

    ASTIA_CHECK(read_text("/tmp/mount-rename-target/a/leaf", readback, sizeof readback));
    ASTIA_CHECK(std::strcmp(readback, "mounted") == 0);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-rename-target/a") ==
                astia::fs::directory_dir);

    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-rename-parent/a") ==
                astia::fs::directory_unknown);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-rename-parent/a") == -ENOENT);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-rename-target/a") == 0);

    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-rename-target/a") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-rename-target/a/leaf") ==
                astia::fs::directory_unknown);

    remove_tree("/tmp/mount-rename-target");
}

ASTIA_TEST(fs_mount_rename_without_mounts_changes_nothing) {
    initialize_filesystem();

    remove_tree("/tmp/plain-rename-source");
    remove_tree("/tmp/plain-rename-target");

    prepare_parent("/tmp/plain-rename-source");
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/plain-rename-source/child",
                                               directory_attributes()) == 0);
    write_text("/tmp/plain-rename-source/child/leaf", "plain");

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/plain-rename-source",
                                            "/tmp/plain-rename-target") == 0);

    char readback[16]{};

    ASTIA_CHECK(
        read_text("/tmp/plain-rename-target/child/leaf", readback, sizeof readback));
    ASTIA_CHECK(std::strcmp(readback, "plain") == 0);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/plain-rename-source") ==
                astia::fs::directory_unknown);

    remove_tree("/tmp/plain-rename-target");
}

ASTIA_TEST(fs_mount_rename_refuses_to_rename_a_mount_point) {
    initialize_filesystem();

    remove_tree("/tmp/mount-point-source");
    remove_tree("/tmp/mount-point-target");

    prepare_directory("/tmp/mount-point-source");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-point-source") == 0);

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-point-source",
                                            "/tmp/mount-point-target") == -EBUSY);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-point-target") ==
                astia::fs::directory_unknown);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-point-source") == 0);

    remove_tree("/tmp/mount-point-source");
}

ASTIA_TEST(fs_mount_rename_refuses_to_replace_a_mount_point) {
    initialize_filesystem();

    remove_tree("/tmp/mount-replace-source");
    remove_tree("/tmp/mount-replace-target");

    prepare_directory("/tmp/mount-replace-source");
    prepare_directory("/tmp/mount-replace-target");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-replace-target") == 0);

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-replace-source",
                                            "/tmp/mount-replace-target") == -EBUSY);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/mount-replace-source") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-replace-target") == 0);

    remove_tree("/tmp/mount-replace-source");
    remove_tree("/tmp/mount-replace-target");
}

ASTIA_TEST(fs_mount_rename_rolls_back_targets_after_backend_failure) {
    initialize_filesystem();

    remove_tree("/tmp/mount-rollback-source");
    remove_tree("/tmp/mount-rollback-target");

    prepare_parent("/tmp/mount-rollback-source");
    prepare_directory("/tmp/mount-rollback-source/a");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-rollback-source/a") == 0);
    write_text("/tmp/mount-rollback-source/a/leaf", "rollback");

    prepare_parent("/tmp/mount-rollback-target");
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/mount-rollback-target/occupied",
                                               directory_attributes()) == 0);
    write_text("/tmp/mount-rollback-target/occupied/keep", "keep");

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-rollback-source",
                                            "/tmp/mount-rollback-target") == -ENOTEMPTY);

    char readback[16]{};

    ASTIA_CHECK(
        read_text("/tmp/mount-rollback-source/a/leaf", readback, sizeof readback));
    ASTIA_CHECK(std::strcmp(readback, "rollback") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-rollback-target/a") == -ENOENT);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-rollback-source/a") == 0);

    remove_tree("/tmp/mount-rollback-target");
    remove_tree("/tmp/mount-rollback-source");
}

ASTIA_TEST(fs_mount_rename_moves_nested_mount_points_coherently) {
    initialize_filesystem();

    remove_tree("/tmp/mount-nested");
    remove_tree("/tmp/mount-nested-target");

    prepare_parent("/tmp/mount-nested");
    prepare_directory("/tmp/mount-nested/a");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-nested/a") == 0);
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/mount-nested/a/b",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-nested/a/b") == 0);

    write_text("/tmp/mount-nested/a/b/leaf", "nested");

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-nested",
                                            "/tmp/mount-nested-target") == 0);

    char readback[16]{};

    ASTIA_CHECK(
        read_text("/tmp/mount-nested-target/a/b/leaf", readback, sizeof readback));
    ASTIA_CHECK(std::strcmp(readback, "nested") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-nested/a/b") == -ENOENT);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-nested-target/a/b") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-nested-target/a") == 0);

    remove_tree("/tmp/mount-nested-target");
}

ASTIA_TEST(fs_mount_rename_refuses_to_stack_two_mounts_on_one_path) {
    initialize_filesystem();

    remove_tree("/tmp/mount-collide-source");
    remove_tree("/tmp/mount-collide-target");

    prepare_parent("/tmp/mount-collide-source");
    prepare_directory("/tmp/mount-collide-source/a");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-collide-source/a") == 0);

    prepare_parent("/tmp/mount-collide-target");
    prepare_directory("/tmp/mount-collide-target/a");
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/mount-collide-target/a") == 0);

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/mount-collide-source",
                                            "/tmp/mount-collide-target") == -EEXIST);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-collide-source/a") == 0);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/mount-collide-target/a") == 0);

    remove_tree("/tmp/mount-collide-source");
    remove_tree("/tmp/mount-collide-target");
}
