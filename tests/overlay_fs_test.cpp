#include "arena.hpp"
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
#include "../src/fs/filesystems/overlay/overlay.hpp"
#include "../src/fs/filesystems/tmpfs/tmpfs.hpp"

#include <cstring>
using astia::operator""_kib;

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    using namespace astia::fs;
    namespace filesystems = astia::fs::filesystems;

    alignas(16) astia::u8 overlay_heap_storage[256_kib];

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
        astia::mm::heap::configure(overlay_heap_storage, sizeof overlay_heap_storage,
                                   no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());

        initialized = true;
    }

    creation_attributes attributes(astia::u16 permissions) {
        return {file_permissions{permissions}, astia::uid_t{}, astia::gid_t{}};
    }

    long write_all(mount& target, const char* path, const char* text,
                   astia::u32 flags = ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_CREAT) {
        auto file = target.open_creating_sync(path, flags, attributes(0644));
        if (!file)
            return -1;

        const astia::usz length = std::strlen(text);

        const long written = file->write(text, static_cast<astia::u32>(length), 0);

        return written == static_cast<long>(length) ? 0 : -1;
    }

    bool read_all(mount& source, const char* path, char* buffer, astia::u32 capacity,
                  long* length) {
        auto file = source.open_sync(path, ASTIA_AIO_O_RDONLY);
        if (!file)
            return false;

        std::memset(buffer, 0, capacity);

        const long count = file->read(buffer, capacity - 1, 0);
        if (count < 0)
            return false;

        buffer[count] = '\0';

        if (length != nullptr)
            *length = count;

        return true;
    }

    bool directory_contains(mount& target, const char* path, const char* wanted) {
        char name[path_max]{};

        file_type type = directory_unknown;

        for (astia::u64 index = 0;; ++index) {
            const long rc = target.read_directory_sync(path, index, name, sizeof name,
                                                       &type, nullptr);
            if (rc < 0)
                return false;

            if (rc == 0)
                return false;

            if (std::strcmp(name, wanted) == 0)
                return true;
        }
    }

    struct fixture {
        filesystems::initrd_mount  lower;
        filesystems::overlay_mount overlay{&lower, new filesystems::tmpfs_mount()};

        fixture() {
            static const astia::u8 shell[]  = "original-shell";
            static const astia::u8 motd[]   = "hello\n";
            static const astia::u8 config[] = "key=value\n";

            ASTIA_CHECK(lower.add("bin/sh",
                                  astia::span<const astia::u8>(shell, sizeof shell - 1),
                                  file_permissions{0755}));
            ASTIA_CHECK(lower.add("etc/motd",
                                  astia::span<const astia::u8>(motd, sizeof motd - 1),
                                  file_permissions{0644}));
            ASTIA_CHECK(lower.add_directory("etc/astia", file_permissions{0755}));
            ASTIA_CHECK(lower.add("etc/astia/conf",
                                  astia::span<const astia::u8>(config, sizeof config - 1),
                                  file_permissions{0640}));
        }
    };
} // namespace

ASTIA_TEST(overlay_reads_the_lower_layer) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(!f.overlay.read_only());
    ASTIA_CHECK(f.overlay.node_type_sync("/bin/sh") == file_type::regular);
    ASTIA_CHECK(f.overlay.node_mode("/bin/sh").permissions().raw() == 0755);
    ASTIA_CHECK(f.overlay.node_type_sync("/bin") == file_type::directory);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/astia") == file_type::directory);
    ASTIA_CHECK(f.overlay.node_inode("/bin/sh") == 0);

    char buffer[64]{};

    ASTIA_CHECK(read_all(f.overlay, "/bin/sh", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "original-shell") == 0);

    ASTIA_CHECK(directory_contains(f.overlay, "/etc", "astia"));
    ASTIA_CHECK(directory_contains(f.overlay, "/etc", "motd"));
}

ASTIA_TEST(overlay_creates_nodes_in_the_upper_layer) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(f.overlay.mkdir_sync("/work", attributes(0755)) == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/work") == file_type::directory);
    ASTIA_CHECK(write_all(f.overlay, "/work/notes.txt", "written-through-overlay") == 0);

    char buffer[64]{};

    ASTIA_CHECK(read_all(f.overlay, "/work/notes.txt", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "written-through-overlay") == 0);
    ASTIA_CHECK(directory_contains(f.overlay, "/work", "notes.txt"));
    ASTIA_CHECK(directory_contains(f.overlay, "/", "work"));
    ASTIA_CHECK(f.overlay.node_inode("/work/notes.txt") != 0);
}

ASTIA_TEST(overlay_symlink_applies_creation_attributes) {
    initialize_runtime();

    filesystems::tmpfs_mount lower;

    filesystems::overlay_mount overlay{&lower, new filesystems::tmpfs_mount()};

    const creation_attributes link{file_permissions{0777}, astia::uid_t{3100},
                                   astia::gid_t{3101}};

    ASTIA_CHECK(overlay.symlink_sync("/target", "/link", link) == 0);
    ASTIA_CHECK(overlay.node_type_sync("/link") == file_type::symlink);
    ASTIA_CHECK(overlay.node_uid("/link") == astia::uid_t{3100});
    ASTIA_CHECK(overlay.node_gid("/link") == astia::gid_t{3101});

    char buffer[16]{};

    ASTIA_CHECK(overlay.readlink_sync("/link", buffer, sizeof buffer) == 7);
    ASTIA_CHECK(std::strcmp(buffer, "/target") == 0);
}

ASTIA_TEST(overlay_symlink_copy_up_keeps_lower_attributes) {
    initialize_runtime();

    filesystems::tmpfs_mount lower;

    const creation_attributes link{file_permissions{0700}, astia::uid_t{3150},
                                   astia::gid_t{3151}};

    ASTIA_CHECK(lower.symlink_sync("/target", "/link", link) == 0);

    filesystems::overlay_mount overlay{&lower, new filesystems::tmpfs_mount()};

    // The copy-up is triggered by a metadata change and must publish the
    // upper link with the lower link's owner, not a default one.
    ASTIA_CHECK(overlay.chmod_sync("/link", file_permissions{0750}) == 0);
    ASTIA_CHECK(overlay.node_type_sync("/link") == file_type::symlink);
    ASTIA_CHECK(overlay.node_uid("/link") == astia::uid_t{3150});
    ASTIA_CHECK(overlay.node_gid("/link") == astia::gid_t{3151});
    ASTIA_CHECK(overlay.node_mode("/link").permissions().raw() == 0750);
}

ASTIA_TEST(overlay_copies_up_before_writing) {
    initialize_runtime();

    fixture f;

    auto file = f.overlay.open_sync("/bin/sh", ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_TRUNC);

    ASTIA_CHECK(file);
    ASTIA_CHECK(file->write("patched", 7, 0) == 7);

    file = {};

    char buffer[64]{};

    ASTIA_CHECK(read_all(f.overlay, "/bin/sh", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "patched") == 0);
    ASTIA_CHECK(f.overlay.node_mode("/bin/sh").permissions().raw() == 0755);

    // The lower mount keeps its original bytes.
    ASTIA_CHECK(read_all(f.lower, "/bin/sh", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "original-shell") == 0);
}

ASTIA_TEST(overlay_hides_deleted_lower_nodes) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(f.overlay.unlink_sync("/etc/motd", false) == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/motd") == directory_unknown);
    ASTIA_CHECK(!f.overlay.open_sync("/etc/motd", ASTIA_AIO_O_RDONLY));
    ASTIA_CHECK(!directory_contains(f.overlay, "/etc", "motd"));
    ASTIA_CHECK(f.lower.node_type_sync("/etc/motd") == file_type::regular);

    ASTIA_CHECK(write_all(f.overlay, "/etc/motd", "recreated") == 0);

    char buffer[32]{};

    ASTIA_CHECK(read_all(f.overlay, "/etc/motd", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "recreated") == 0);
    ASTIA_CHECK(directory_contains(f.overlay, "/etc", "motd"));
}

ASTIA_TEST(overlay_enforces_directory_semantics) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(f.overlay.mkdir_sync("/etc/astia", attributes(0755)) == -EEXIST);
    ASTIA_CHECK(f.overlay.mkdir_sync("/bin/sh", attributes(0755)) == -EEXIST);
    ASTIA_CHECK(f.overlay.mkdir_sync("/work", attributes(0755)) == 0);
    ASTIA_CHECK(write_all(f.overlay, "/work/file", "x") == 0);
    ASTIA_CHECK(f.overlay.mkdir_sync("/work", attributes(0755)) == -EEXIST);
    ASTIA_CHECK(f.overlay.unlink_sync("/work", true) == -ENOTEMPTY);
    ASTIA_CHECK(f.overlay.unlink_sync("/work", false) == -EISDIR);
    ASTIA_CHECK(f.overlay.unlink_sync("/bin/sh", true) == -ENOTDIR);
    ASTIA_CHECK(f.overlay.unlink_sync("/work/file", true) == -ENOTDIR);
    ASTIA_CHECK(f.overlay.unlink_sync("/work/file", false) == 0);
    ASTIA_CHECK(f.overlay.unlink_sync("/work", true) == 0);
}

ASTIA_TEST(overlay_renames_files_and_keeps_lower_hidden) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(write_all(f.overlay, "/etc/new-name", "renamed") == 0);
    ASTIA_CHECK(f.overlay.rename_sync("/etc/new-name", "/etc/final-name") == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/new-name") == directory_unknown);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/final-name") == file_type::regular);

    char buffer[32]{};

    ASTIA_CHECK(read_all(f.overlay, "/etc/final-name", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "renamed") == 0);

    // Renaming a lower-only file copies it up and whiteouts the old name.
    ASTIA_CHECK(f.overlay.rename_sync("/etc/astia/conf", "/etc/astia/conf.moved") == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/astia/conf") == directory_unknown);
    ASTIA_CHECK(
        read_all(f.overlay, "/etc/astia/conf.moved", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "key=value\n") == 0);

    // A lower directory cannot be renamed without merging its subtree.
    ASTIA_CHECK(f.overlay.rename_sync("/etc/astia", "/etc/other") == -EXDEV);

    // Renaming a name onto itself is a no-op, not a whiteout.
    ASTIA_CHECK(f.overlay.rename_sync("/etc/final-name", "/etc/final-name") == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/final-name") == file_type::regular);
}

ASTIA_TEST(overlay_rename_over_a_lower_name_keeps_the_new_file) {
    initialize_runtime();

    fixture f;

    // The destination exists in the lower layer only.  The renamed copy in
    // the upper layer must be visible: a whiteout on the destination would
    // hide it, because node_type_sync() consults the whiteouts before the upper
    // layer.
    ASTIA_CHECK(write_all(f.overlay, "/etc/replacement", "replacement") == 0);
    ASTIA_CHECK(f.overlay.rename_sync("/etc/replacement", "/etc/astia/conf") == 0);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/replacement") == directory_unknown);
    ASTIA_CHECK(f.overlay.node_type_sync("/etc/astia/conf") == file_type::regular);

    char buffer[64]{};

    ASTIA_CHECK(read_all(f.overlay, "/etc/astia/conf", buffer, sizeof buffer, nullptr));
    ASTIA_CHECK(std::strcmp(buffer, "replacement") == 0);
}

ASTIA_TEST(overlay_metadata_changes_copy_up) {
    initialize_runtime();

    fixture f;

    ASTIA_CHECK(f.overlay.chmod_sync("/etc/astia/conf", file_permissions{0600}) == 0);
    ASTIA_CHECK(f.overlay.node_mode("/etc/astia/conf").permissions().raw() == 0600);
    ASTIA_CHECK(f.lower.node_mode("/etc/astia/conf").permissions().raw() == 0640);
    ASTIA_CHECK(
        f.overlay.chown_sync("/etc/astia/conf", astia::uid_t{7}, astia::gid_t{9}) == 0);
    ASTIA_CHECK(f.overlay.node_uid("/etc/astia/conf") == astia::uid_t{7});
    ASTIA_CHECK(f.overlay.node_gid("/etc/astia/conf") == astia::gid_t{9});
}

ASTIA_TEST(overlay_type_requires_a_lower_layer) {
    initialize_runtime();

    filesystems::overlay_filesystem type;

    ASTIA_CHECK(type.mount(nullptr) == nullptr);
    ASTIA_CHECK(!type.attach(nullptr));

    filesystems::initrd_mount lower;
    static const astia::u8    data[] = "x";

    ASTIA_CHECK(lower.add("file", astia::span<const astia::u8>(data, sizeof data - 1),
                          file_permissions{0644}));
    ASTIA_CHECK(type.attach(&lower));
    ASTIA_CHECK(!type.attach(&lower));

    mount* instance = type.mount(nullptr);

    ASTIA_CHECK(instance != nullptr);
    ASTIA_CHECK(!instance->read_only());
    ASTIA_CHECK(instance->node_type_sync("/file") == file_type::regular);

    type.destroy_mount(instance);
}
