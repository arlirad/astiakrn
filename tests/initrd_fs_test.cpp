#include "arena.hpp"
#include "cpio_writer.hpp"
#include "heap_exhaustion.hpp"
#include "test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include <astia/fs.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../src/fs/filesystems/initrd/initrd.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using astia::operator""_kib;

static_assert(astia::fs::path_max == 4096, "kernel path_max must match libc PATH_MAX");

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    // Enough for the entry table, the path index, the readdir cache and the
    // cpio image of the large-directory test (a few thousand entries).
    alignas(16) astia::u8 initrd_heap_storage[2048_kib];

    bool no_mapping(astia::u64, astia::u64) {
        return true;
    }

    // Test registration itself allocates through the kernel allocator, so the
    // heap must be ready before the first ASTIA_TEST registrar runs.
    struct runtime_bootstrap {
        runtime_bootstrap() {
            astia_test::map_arena();

            astia::mm::memory_map map;

            map.add(astia_test::arena_base, astia_test::arena_size,
                    astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);
            astia::mm::heap::configure(initrd_heap_storage, sizeof initrd_heap_storage,
                                       no_mapping);

            if (!astia::mm::heap::init())
                std::abort();

            // The context-owned filesystem state is allocated lazily, just as
            // fs::init() does in the kernel; make sure it exists before tests
            // deliberately exhaust the heap.
            (void) astia::fs::filesystems::initrd_type();
        }
    } runtime_bootstrap_instance;
} // namespace

ASTIA_TEST(initrd_filesystem_attach_reports_allocation_failure) {
    astia_test::heap_exhaustion exhaustion;

    ASTIA_CHECK(exhaustion.acquire());

    astia::initrd::archive archive;

    ASTIA_CHECK(!astia::fs::filesystems::initrd_type().attach(archive));
}

ASTIA_TEST(initrd_open_returns_empty_when_file_allocation_fails) {
    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x42};

    ASTIA_CHECK(mount.add("oom", astia::span<const astia::u8>(data, sizeof data)));

    {
        astia_test::heap_exhaustion exhaustion;

        ASTIA_CHECK(exhaustion.acquire());
        ASTIA_CHECK(!mount.open_sync("/oom", 0));
    }

    auto handle = mount.open_sync("/oom", 0);

    ASTIA_CHECK(handle);

    astia::u8 byte = 0;

    ASTIA_CHECK(handle && handle->read(&byte, sizeof byte) == 1);
    ASTIA_CHECK(byte == 0x42);
}

ASTIA_TEST(initrd_entry_table_grows_past_a_fixed_cap) {
    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x7b};

    // The table used to be a fixed 128-slot array; a dev initrd with ssh
    // and a few dotfile directories already exceeded it.
    for (astia::u32 i = 0; i < 300; ++i) {
        char name[8] = {'e', static_cast<char>('0' + (i / 100) % 10),
                        static_cast<char>('0' + (i / 10) % 10),
                        static_cast<char>('0' + i % 10), '\0'};

        ASTIA_CHECK(mount.add(name, astia::span<const astia::u8>(data, sizeof data)));
    }

    auto handle = mount.open_sync("/e299", 0);

    ASTIA_CHECK(handle);
    ASTIA_CHECK(handle && handle->size() == 1);

    astia::u8 byte = 0;

    ASTIA_CHECK(handle && handle->read(&byte, sizeof byte) == 1);
    ASTIA_CHECK(byte == 0x7b);
}

ASTIA_TEST(initrd_accepts_paths_at_path_max) {
    constexpr astia::usz name_length = astia::fs::path_max - 2;

    char name[name_length + 1]{};
    char absolute[astia::fs::path_max]{};

    for (astia::usz i = 0; i < name_length; ++i) {
        name[i] = static_cast<char>('a' + i % 26);
    }

    absolute[0] = '/';

    for (astia::usz i = 0; i < name_length; ++i) {
        absolute[i + 1] = name[i];
    }

    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x5a};

    ASTIA_CHECK(mount.add(name, astia::span<const astia::u8>(data, sizeof data)));

    auto handle = mount.open_sync(absolute, 0);

    ASTIA_CHECK(handle);
    ASTIA_CHECK(handle && handle->size() == 1);

    char listed[astia::fs::path_max]{};

    astia::fs::file_type listed_type = astia::fs::directory_unknown;

    astia::u64 listed_inode = 1;

    ASTIA_CHECK(mount.read_directory_sync("/", 0, listed, sizeof listed, &listed_type,
                                          &listed_inode) == 1);
    ASTIA_CHECK(listed_type == astia::fs::file_type::regular);
    ASTIA_CHECK(std::strcmp(listed, name) == 0);
    ASTIA_CHECK(listed_inode == 0);
}

ASTIA_TEST(initrd_mounts_zero_length_regular_files) {
    astia_test::cpio_writer writer;
    const astia::u8         payload[] = {0x42};

    writer.add_empty_regular("empty");
    writer.add_regular("filled", astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_directory("emptydir");
    writer.add_symlink("link", "filled");
    writer.add_empty_symlink("empty-link");

    std::vector<astia::u8> image = writer.finish();

    astia::initrd::archive archive;

    ASTIA_CHECK(astia::initrd::open(image.data(), image.size(), archive));

    astia::fs::filesystems::initrd_mount mount;

    ASTIA_CHECK(mount.attach(archive));

    ASTIA_CHECK(mount.node_type_sync("/empty") == astia::fs::file_type::regular);
    ASTIA_CHECK(mount.node_mode("/empty").is_regular());
    ASTIA_CHECK(mount.node_mode("/empty").permissions().raw() == 0644);

    auto empty = mount.open_sync("/empty", 0);

    ASTIA_CHECK(empty);
    ASTIA_CHECK(empty && empty->size() == 0);

    astia::u8 byte = 0xa5;

    ASTIA_CHECK(empty && empty->read(&byte, sizeof byte) == 0);
    ASTIA_CHECK(byte == 0xa5);

    auto filled = mount.open_sync("/filled", 0);

    ASTIA_CHECK(filled);
    ASTIA_CHECK(filled && filled->size() == 1);
    ASTIA_CHECK(filled && filled->read(&byte, sizeof byte) == 1);
    ASTIA_CHECK(byte == 0x42);

    // A zero-length link is still a special entry: the documented behaviour
    // is to skip links rather than surface them as empty regular files.
    ASTIA_CHECK(mount.node_type_sync("/link") == astia::fs::directory_unknown);
    ASTIA_CHECK(!mount.open_sync("/link", 0));
    ASTIA_CHECK(mount.node_type_sync("/empty-link") == astia::fs::directory_unknown);
    ASTIA_CHECK(!mount.open_sync("/empty-link", 0));

    ASTIA_CHECK(mount.node_type_sync("/emptydir") == astia::fs::file_type::directory);

    char name[astia::fs::path_max]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 1;

    ASTIA_CHECK(
        mount.read_directory_sync("/emptydir", 0, name, sizeof name, &type, &inode) == 0);

    bool saw_empty  = false;
    bool saw_filled = false;

    for (astia::u64 index = 0;; ++index) {
        const long listed =
            mount.read_directory_sync("/", index, name, sizeof name, &type, &inode);
        if (listed <= 0)
            break;

        if (std::strcmp(name, "empty") == 0) {
            saw_empty = true;

            ASTIA_CHECK(type == astia::fs::file_type::regular);
        }
        else if (std::strcmp(name, "filled") == 0) {
            saw_filled = true;
        }
    }

    ASTIA_CHECK(saw_empty);
    ASTIA_CHECK(saw_filled);
}

ASTIA_TEST(initrd_lookups_are_bounded_by_stored_name_lengths) {
    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x42};

    ASTIA_CHECK(mount.add("a", astia::span<const astia::u8>(data, sizeof data)));

    ASTIA_CHECK(mount.node_type_sync("/a") == astia::fs::file_type::regular);
    ASTIA_CHECK(mount.node_type_sync("/x") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/ab") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/abcdef") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/a/b") == astia::fs::directory_unknown);
    ASTIA_CHECK(!mount.node_mode("/abcdef").exists());
    ASTIA_CHECK(!mount.open_sync("/abcdef", 0));
    ASTIA_CHECK(mount.open_sync("/a", 0));
}

ASTIA_TEST(initrd_implicit_directory_prefix_checks_are_bounded) {
    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x42};

    ASTIA_CHECK(mount.add("dir/child", astia::span<const astia::u8>(data, sizeof data)));

    ASTIA_CHECK(mount.node_type_sync("/dir") == astia::fs::file_type::directory);
    ASTIA_CHECK(mount.node_mode("/dir").is_directory());
    ASTIA_CHECK(mount.node_type_sync("/dirx") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/directory/with/a/long/name") ==
                astia::fs::directory_unknown);
    ASTIA_CHECK(!mount.node_mode("/directory/with/a/long/name").exists());
}

ASTIA_TEST(initrd_read_directory_reports_short_names) {
    astia::fs::filesystems::initrd_mount mount;
    const astia::u8                      data[] = {0x7a};

    char name[4]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 1;

    ASTIA_CHECK(mount.add("a", astia::span<const astia::u8>(data, sizeof data)));

    ASTIA_CHECK(mount.read_directory_sync("/", 0, name, sizeof name, &type, &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "a") == 0);
    ASTIA_CHECK(type == astia::fs::file_type::regular);
    ASTIA_CHECK(inode == 0);
    ASTIA_CHECK(mount.read_directory_sync("/", 1, name, sizeof name, &type, &inode) == 0);
}

ASTIA_TEST(initrd_read_directory_lists_duplicate_names_once) {
    astia_test::cpio_writer writer;
    const astia::u8         payload[] = {0x5a};

    // "alpha" is a file whose directory form follows later; "beta" is the
    // reverse.  The first occurrence in archive order must win for both, and
    // the listing must stay in archive order ("zeta" is added first even
    // though it sorts last by name).
    writer.add_regular("tree/zeta",
                       astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_regular("tree/alpha",
                       astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_regular("tree/alpha/child",
                       astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_regular("tree/beta/inner",
                       astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_regular("tree/beta",
                       astia::span<const astia::u8>(payload, sizeof payload));
    writer.add_regular("tree/gamma",
                       astia::span<const astia::u8>(payload, sizeof payload));

    std::vector<astia::u8> image = writer.finish();

    astia::initrd::archive archive;

    ASTIA_CHECK(astia::initrd::open(image.data(), image.size(), archive));

    astia::fs::filesystems::initrd_mount mount;

    ASTIA_CHECK(mount.attach(archive));

    struct expected_entry {
        const char*          name;
        astia::fs::file_type type;
    };

    const expected_entry expected[] = {
        {"zeta", astia::fs::file_type::regular},
        {"alpha", astia::fs::file_type::regular},
        {"beta", astia::fs::file_type::directory},
        {"gamma", astia::fs::file_type::regular},
    };

    char name[astia::fs::path_max]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 1;

    for (astia::u32 i = 0; i < sizeof expected / sizeof expected[0]; ++i) {
        ASTIA_CHECK(
            mount.read_directory_sync("/tree", i, name, sizeof name, &type, &inode) == 1);
        ASTIA_CHECK(std::strcmp(name, expected[i].name) == 0);
        ASTIA_CHECK(type == expected[i].type);
        ASTIA_CHECK(inode == 0);
    }

    ASTIA_CHECK(mount.read_directory_sync("/tree", 4, name, sizeof name, &type, &inode) ==
                0);
}

ASTIA_TEST(initrd_read_directory_handles_thousands_of_children) {
    astia_test::cpio_writer writer;
    const astia::u8         payload[] = {0x7b};
    constexpr astia::u32    pairs     = 1000;

    // Every name appears twice: first as a regular file, then as its
    // directory form.  2000 entries in one directory would make the old
    // quadratic duplicate scan the dominant cost of the first readdir.
    for (astia::u32 i = 0; i < pairs; ++i) {
        char file[32];
        char child[40];

        std::snprintf(file, sizeof file, "big/e%04u", static_cast<unsigned>(i));
        std::snprintf(child, sizeof child, "big/e%04u/child", static_cast<unsigned>(i));

        writer.add_regular(file, astia::span<const astia::u8>(payload, sizeof payload));
        writer.add_regular(child, astia::span<const astia::u8>(payload, sizeof payload));
    }

    std::vector<astia::u8> image = writer.finish();

    astia::initrd::archive archive;

    ASTIA_CHECK(astia::initrd::open(image.data(), image.size(), archive));

    astia::fs::filesystems::initrd_mount mount;

    ASTIA_CHECK(mount.attach(archive));

    char name[astia::fs::path_max]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 1;

    for (astia::u32 i = 0; i < pairs; ++i) {
        ASTIA_CHECK(
            mount.read_directory_sync("/big", i, name, sizeof name, &type, &inode) == 1);

        char expected[16];

        std::snprintf(expected, sizeof expected, "e%04u", static_cast<unsigned>(i));

        ASTIA_CHECK(std::strcmp(name, expected) == 0);
        ASTIA_CHECK(type == astia::fs::file_type::regular);
        ASTIA_CHECK(inode == 0);
    }

    ASTIA_CHECK(
        mount.read_directory_sync("/big", pairs, name, sizeof name, &type, &inode) == 0);
}

ASTIA_TEST(initrd_mount_is_read_only) {
    astia::fs::filesystems::initrd_mount mount;

    ASTIA_CHECK(mount.read_only());
    ASTIA_CHECK(mount.mkdir_sync("/x", astia::fs::creation_attributes{
                                           astia::fs::default_directory_permissions,
                                           astia::uid_t{}, astia::gid_t{}}) == -EROFS);
    ASTIA_CHECK(mount.unlink_sync("/x", false) == -EROFS);
    ASTIA_CHECK(mount.rename_sync("/a", "/b") == -EROFS);
    ASTIA_CHECK(mount.link_sync("/a", "/b") == -EROFS);
    ASTIA_CHECK(mount.symlink_sync("/a", "/b",
                                   astia::fs::creation_attributes{
                                       astia::fs::default_symlink_permissions,
                                       astia::uid_t{}, astia::gid_t{}}) == -EROFS);
    ASTIA_CHECK(mount.chmod_sync("/a", astia::fs::default_file_permissions) == -EROFS);
    ASTIA_CHECK(mount.chmod_verified_sync("/a", 1, astia::fs::default_file_permissions) ==
                -EROFS);
    ASTIA_CHECK(mount.chown_sync("/a", astia::uid_t{0}, astia::gid_t{0}) == -EROFS);
}
