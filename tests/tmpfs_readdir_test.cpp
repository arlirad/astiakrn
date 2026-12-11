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

#include "../src/fs/filesystem.hpp"
#include "../src/fs/filesystems/tmpfs/tmpfs.hpp"
#include "../src/fs/filesystems/tmpfs/tmpfs_internal.hpp"

#include <cstdio>
#include <cstring>
#include <new>
using astia::operator""_kib;

static_assert(astia::fs::path_max == 4096, "kernel path_max must match libc PATH_MAX");

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    alignas(16) astia::u8 tmpfs_test_heap_storage[256_kib];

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
        astia::mm::heap::configure(tmpfs_test_heap_storage,
                                   sizeof tmpfs_test_heap_storage, no_mapping);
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

    astia::fs::creation_attributes fifo_attributes(astia::u16 permissions) {
        return astia::fs::creation_attributes{astia::fs::file_permissions(permissions),
                                              astia::uid_t{}, astia::gid_t{}};
    }

    astia::fs::creation_attributes symlink_attributes() {
        return astia::fs::creation_attributes{astia::fs::default_symlink_permissions,
                                              astia::uid_t{}, astia::gid_t{}};
    }

    void make_directory_path(char* path, astia::u32 length) {
        path[0] = '/';

        for (astia::u32 i = 1; i < length; ++i) {
            path[i] = static_cast<char>('a' + i % 26);
        }

        path[length] = '\0';
    }

    void long_path(char* out, astia::u32 length, char fill) {
        out[0] = '/';

        for (astia::u32 i = 1; i < length; ++i) {
            out[i] = fill;
        }

        out[length] = '\0';
    }

    void child_path(char* out, const char* parent, const char* name) {
        astia::u32 at = 0;

        while (parent[at] != '\0') {
            out[at] = parent[at];

            ++at;
        }

        out[at++] = '/';

        for (astia::u32 i = 0; name[i] != '\0'; ++i) {
            out[at++] = name[i];
        }

        out[at] = '\0';
    }

    class fault_directory_mount final : public astia::fs::mount {
        public:
        static constexpr astia::u64 no_failure = ~astia::u64{0};

        void configure(astia::u64 entries, astia::u64 fail_at) {
            _entries = entries;
            _fail_at = fail_at;
        }

        long read_directory_sync(const char* path, astia::u64 index, char* name,
                                 astia::u32 capacity, astia::fs::file_type* type,
                                 astia::u64* inode) override {
            if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
                return -EINVAL;

            if (index >= _fail_at)
                return -EIO;

            if (index >= _entries)
                return 0;

            const char* selected = index == 0 ? "first" : "second";

            astia::u32 length = 0;

            while (selected[length] != '\0') {
                ++length;
            }

            if (length + 1 > capacity)
                return -ENAMETOOLONG;

            for (astia::u32 i = 0; i <= length; ++i) {
                name[i] = selected[i];
            }

            *type = astia::fs::directory_reg;

            if (inode != nullptr)
                *inode = index + 1;

            return 1;
        }

        private:
        astia::u64 _entries = 0;
        astia::u64 _fail_at = no_failure;
    };

    class fault_directory_filesystem final : public astia::fs::filesystem {
        public:
        const char* name() const override {
            return "faultfs";
        }

        astia::fs::mount* mount(const char*) const override {
            return &_mount;
        }

        fault_directory_mount& instance() const {
            return _mount;
        }

        private:
        mutable fault_directory_mount _mount;
    };

    class identity_directory_file final : public astia::fs::file {
        public:
        astia::fs::file_mode mode() const override {
            return astia::fs::file_mode(astia::fs::directory_dir,
                                        astia::fs::default_directory_permissions);
        }

        astia::u64 inode() const override {
            return 7;
        }
    };

    long copy_directory_entry(const char* value, char* name, astia::u32 capacity,
                              astia::fs::file_type* type, astia::u64* inode,
                              astia::u64 inode_value) {
        astia::u32 length = 0;

        while (value[length] != '\0') {
            ++length;
        }

        if (length + 1 > capacity)
            return -ENAMETOOLONG;

        for (astia::u32 i = 0; i <= length; ++i) {
            name[i] = value[i];
        }

        *type = astia::fs::directory_reg;

        if (inode != nullptr)
            *inode = inode_value;

        return 1;
    }

    class identity_directory_mount final : public astia::fs::mount {
        public:
        astia::mm::shptr<astia::fs::open_file>
        open_sync(const char* path, astia::u32 flags, long*) override {
            if (path == nullptr || path[0] != '/' || path[1] != '\0')
                return {};

            auto file = astia::mm::share<identity_directory_file>();

            return file ? astia::mm::share<astia::fs::open_file>(file, flags)
                        : astia::mm::shptr<astia::fs::open_file>{};
        }

        long read_directory_sync(const char*, astia::u64 index, char* name,
                                 astia::u32 capacity, astia::fs::file_type* type,
                                 astia::u64* inode) override {
            if (index != 0)
                return 0;

            return copy_directory_entry("replacement", name, capacity, type, inode, 8);
        }

        long read_directory_node_sync(astia::u64 node, astia::u64 index, char* name,
                                      astia::u32 capacity, astia::fs::file_type* type,
                                      astia::u64* inode) override {
            if (node != 7)
                return -ENOENT;

            if (index != 0)
                return 0;

            return copy_directory_entry("original", name, capacity, type, inode, 7);
        }

        astia::fs::file_type node_type_sync(const char*) const override {
            return astia::fs::directory_dir;
        }

        astia::fs::file_mode node_mode(const char*) const override {
            return astia::fs::file_mode(astia::fs::directory_dir,
                                        astia::fs::default_directory_permissions);
        }

        astia::u64 node_inode(const char*) const override {
            return 7;
        }

        long node_path(astia::u64 inode, char* buffer,
                       astia::u32 capacity) const override {
            if (inode != 7)
                return -ENOENT;

            if (capacity < 2)
                return -ENAMETOOLONG;

            buffer[0] = '/';
            buffer[1] = '\0';

            return 0;
        }
    };

    class identity_directory_filesystem final : public astia::fs::filesystem {
        public:
        const char* name() const override {
            return "identityfs";
        }

        astia::fs::mount* mount(const char*) const override {
            return &_mount;
        }

        identity_directory_mount& instance() const {
            return _mount;
        }

        private:
        mutable identity_directory_mount _mount;
    };

    identity_directory_mount& mount_identity_directory() {
        initialize_filesystem();

        static identity_directory_filesystem filesystem;

        static bool registered = false;

        (void) astia::fs::unmount_type("/tmp/identity");
        (void) astia::fs::remove_path_sync("/tmp/identity", true);

        ASTIA_CHECK(
            astia::fs::make_directory_sync("/tmp/identity", directory_attributes()) == 0);

        if (!registered) {
            ASTIA_CHECK(astia::fs::register_type(&filesystem) == 0);

            registered = true;
        }

        ASTIA_CHECK(astia::fs::mount_type(filesystem.name(), "/tmp/identity") == 0);

        return filesystem.instance();
    }

    void unmount_identity_directory() {
        ASTIA_CHECK(astia::fs::unmount_type("/tmp/identity") == 0);
        ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/identity", true) == 0);
    }

    fault_directory_mount& mount_fault_directory(astia::u64 entries, astia::u64 fail_at) {
        initialize_filesystem();

        static fault_directory_filesystem filesystem;

        static bool registered = false;

        (void) astia::fs::unmount_type("/tmp/fault");
        (void) astia::fs::remove_path_sync("/tmp/fault", true);

        ASTIA_CHECK(
            astia::fs::make_directory_sync("/tmp/fault", directory_attributes()) == 0);

        if (!registered) {
            ASTIA_CHECK(astia::fs::register_type(&filesystem) == 0);

            registered = true;
        }

        filesystem.instance().configure(entries, fail_at);

        ASTIA_CHECK(astia::fs::mount_type(filesystem.name(), "/tmp/fault") == 0);

        return filesystem.instance();
    }

    void unmount_fault_directory() {
        ASTIA_CHECK(astia::fs::unmount_type("/tmp/fault") == 0);
        ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fault", true) == 0);
    }
} // namespace

ASTIA_TEST(tmpfs_readdir_lists_children_under_a_long_directory_path) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    char parent[astia::fs::path_max]{};

    const astia::u32 parent_length = 300;

    make_directory_path(parent, parent_length);

    ASTIA_CHECK(mount.mkdir_sync(parent, directory_attributes()) == 0);

    char child[astia::fs::path_max]{};

    child_path(child, parent, "a");
    ASTIA_CHECK(mount.mkdir_sync(child, directory_attributes()) == 0);

    child_path(child, parent, "b");
    ASTIA_CHECK(mount.mkdir_sync(child, directory_attributes()) == 0);

    char name[256]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(mount.read_directory_sync(parent, 0, name, sizeof name, &type, nullptr) ==
                1);
    ASTIA_CHECK(std::strcmp(name, "a") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);

    ASTIA_CHECK(mount.read_directory_sync(parent, 1, name, sizeof name, &type, nullptr) ==
                1);
    ASTIA_CHECK(std::strcmp(name, "b") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);

    ASTIA_CHECK(mount.read_directory_sync(parent, 2, name, sizeof name, &type, nullptr) ==
                0);
}

ASTIA_TEST(tmpfs_readdir_bounds_names_by_component_capacity) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/d", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/d/abcdefgh", directory_attributes()) == 0);

    char exact[9]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(mount.read_directory_sync("/d", 0, exact, sizeof exact, &type, nullptr) ==
                1);
    ASTIA_CHECK(std::strcmp(exact, "abcdefgh") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);

    char guarded[12];

    std::memset(guarded, 0x7f, sizeof guarded);

    ASTIA_CHECK(mount.read_directory_sync("/d", 0, guarded, 8, &type, nullptr) ==
                -ENAMETOOLONG);

    for (astia::u32 i = 0; i < sizeof guarded; ++i) {
        ASTIA_CHECK(static_cast<unsigned char>(guarded[i]) == 0x7f);
    }
}

ASTIA_TEST(tmpfs_readdir_reports_stable_inode_identity) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/identity", directory_attributes()) == 0);

    auto file = mount.open_sync("/identity/file", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    ASTIA_CHECK(file);

    ASTIA_CHECK(mount.link_sync("/identity/file", "/identity/link") == 0);
    ASTIA_CHECK(mount.mkdir_sync("/identity/nested", directory_attributes()) == 0);

    char name[256]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    astia::u64 inode = 0;

    ASTIA_CHECK(
        mount.read_directory_sync("/identity", 0, name, sizeof name, &type, &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "file") == 0);
    ASTIA_CHECK(type == astia::fs::directory_reg);
    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(inode == mount.node_inode("/identity/file"));

    astia::u64 file_inode = inode;

    ASTIA_CHECK(
        mount.read_directory_sync("/identity", 1, name, sizeof name, &type, &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "link") == 0);
    ASTIA_CHECK(type == astia::fs::directory_reg);
    ASTIA_CHECK(inode == file_inode);
    ASTIA_CHECK(mount.node_inode("/identity/link") == file_inode);

    ASTIA_CHECK(
        mount.read_directory_sync("/identity", 2, name, sizeof name, &type, &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "nested") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);
    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(inode == mount.node_inode("/identity/nested"));

    astia::u64 nested_inode = inode;

    ASTIA_CHECK(
        mount.read_directory_sync("/identity", 0, name, sizeof name, &type, &inode) == 1);
    ASTIA_CHECK(inode == file_inode);
    ASTIA_CHECK(nested_inode != file_inode);

    ASTIA_CHECK(
        mount.read_directory_sync("/identity", 3, name, sizeof name, &type, &inode) == 0);
}

ASTIA_TEST(tmpfs_mkdir_rejects_symlink_entries_without_following) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/dir", directory_attributes()) == 0);
    ASTIA_CHECK(
        mount.symlink_sync("/does/not/exist", "/dangling", symlink_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/dangling", directory_attributes()) == -EEXIST);
    ASTIA_CHECK(mount.node_type_sync("/dangling") == astia::fs::directory_lnk);
    ASTIA_CHECK(mount.node_type_sync("/does/not/exist") == astia::fs::directory_unknown);

    ASTIA_CHECK(mount.symlink_sync("/dir", "/dirlink", symlink_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/dirlink", directory_attributes()) == -EEXIST);
    ASTIA_CHECK(mount.node_type_sync("/dirlink") == astia::fs::directory_lnk);

    ASTIA_CHECK(mount.mkdir_sync("/plain", directory_attributes()) == 0);
    ASTIA_CHECK(mount.node_type_sync("/plain") == astia::fs::directory_dir);
}

ASTIA_TEST(fs_link_path_links_a_symlink_without_following) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/link-alias", false);
    (void) astia::fs::remove_path_sync("/tmp/link-src", false);

    ASTIA_CHECK(astia::fs::make_symlink_sync("/tmp/link-missing", "/tmp/link-src",
                                             symlink_attributes()) == 0);
    ASTIA_CHECK(astia::fs::link_path_sync("/tmp/link-src", "/tmp/link-alias") == 0);

    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/link-alias") == astia::fs::directory_lnk);
    ASTIA_CHECK(astia::fs::node_inode("/tmp/link-alias") ==
                astia::fs::node_inode("/tmp/link-src"));
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/link-missing") ==
                astia::fs::directory_unknown);

    char target[64]{};

    ASTIA_CHECK(astia::fs::read_symlink_sync("/tmp/link-alias", target, sizeof target) ==
                static_cast<long>(__builtin_strlen("/tmp/link-missing")));
    ASTIA_CHECK(std::strcmp(target, "/tmp/link-missing") == 0);

    (void) astia::fs::remove_path_sync("/tmp/link-alias", false);
    (void) astia::fs::remove_path_sync("/tmp/link-src", false);
}

ASTIA_TEST(fs_make_directory_through_symlinked_parent_creates_in_target) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/parent-link", false);
    (void) astia::fs::remove_path_sync("/tmp/real-parent", true);

    ASTIA_CHECK(astia::fs::make_directory_sync(
                    "/tmp/real-parent",
                    astia::fs::creation_attributes{astia::fs::file_permissions{0755},
                                                   astia::uid_t{}, astia::gid_t{}}) == 0);
    ASTIA_CHECK(astia::fs::make_symlink_sync("/tmp/real-parent", "/tmp/parent-link",
                                             symlink_attributes()) == 0);

    // Only the final component is exempt from symlink resolution: an
    // intermediate symlink is followed, so the new directory lands in the
    // target and carries its creation attributes there.
    ASTIA_CHECK(
        astia::fs::make_directory_sync(
            "/tmp/parent-link/child",
            astia::fs::creation_attributes{astia::fs::file_permissions{0750},
                                           astia::uid_t{9000}, astia::gid_t{9001}}) == 0);

    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/real-parent/child") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/parent-link") ==
                astia::fs::directory_lnk);
    // Repeating the creation through the symlink sees the name already
    // present in the target, proving the first call landed there.
    ASTIA_CHECK(astia::fs::make_directory_sync(
                    "/tmp/parent-link/child",
                    astia::fs::creation_attributes{astia::fs::file_permissions{0755},
                                                   astia::uid_t{}, astia::gid_t{}}) ==
                -EEXIST);
    ASTIA_CHECK(astia::fs::node_mode("/tmp/real-parent/child").permissions().raw() ==
                0750);
    ASTIA_CHECK(astia::fs::node_uid("/tmp/real-parent/child") == astia::uid_t{9000});
    ASTIA_CHECK(astia::fs::node_gid("/tmp/real-parent/child") == astia::gid_t{9001});

    (void) astia::fs::remove_path_sync("/tmp/parent-link", false);
    (void) astia::fs::remove_path_sync("/tmp/real-parent", true);
}

ASTIA_TEST(fs_link_path_follows_a_symlink_only_when_requested) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/follow-alias", false);
    (void) astia::fs::remove_path_sync("/tmp/follow-link", false);
    (void) astia::fs::remove_path_sync("/tmp/follow-target", false);

    auto target = astia::fs::open_creating_sync(
        "/tmp/follow-target", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {});

    ASTIA_CHECK(target);
    ASTIA_CHECK(astia::fs::make_symlink_sync("/tmp/follow-target", "/tmp/follow-link",
                                             symlink_attributes()) == 0);
    ASTIA_CHECK(
        astia::fs::link_path_sync("/tmp/follow-link", "/tmp/follow-alias", true) == 0);

    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/follow-alias") ==
                astia::fs::directory_reg);
    ASTIA_CHECK(astia::fs::node_inode("/tmp/follow-alias") ==
                astia::fs::node_inode("/tmp/follow-target"));
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/follow-link") ==
                astia::fs::directory_lnk);

    (void) astia::fs::remove_path_sync("/tmp/follow-alias", false);
    (void) astia::fs::remove_path_sync("/tmp/follow-link", false);
    (void) astia::fs::remove_path_sync("/tmp/follow-target", false);
}

ASTIA_TEST(fs_link_path_rejects_an_existing_new_path_without_following_it) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/exists-src", false);
    (void) astia::fs::remove_path_sync("/tmp/exists-new", false);

    auto source = astia::fs::open_creating_sync(
        "/tmp/exists-src", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {});

    ASTIA_CHECK(source);
    ASTIA_CHECK(astia::fs::make_symlink_sync("/tmp/exists-missing", "/tmp/exists-new",
                                             symlink_attributes()) == 0);
    ASTIA_CHECK(astia::fs::link_path_sync("/tmp/exists-src", "/tmp/exists-new") ==
                -EEXIST);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/exists-new") == astia::fs::directory_lnk);

    (void) astia::fs::remove_path_sync("/tmp/exists-new", false);
    (void) astia::fs::remove_path_sync("/tmp/exists-src", false);
}

ASTIA_TEST(fs_link_path_rejects_a_directory_old_path) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/link-dir-alias", false);
    (void) astia::fs::remove_path_sync("/tmp/link-dir", true);

    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/link-dir", directory_attributes()) ==
                0);
    ASTIA_CHECK(astia::fs::link_path_sync("/tmp/link-dir", "/tmp/link-dir-alias") ==
                -EPERM);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/link-dir-alias") ==
                astia::fs::directory_unknown);

    (void) astia::fs::remove_path_sync("/tmp/link-dir", true);
}

ASTIA_TEST(tmpfs_node_limit_reports_enospc_for_a_new_file) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount{2};

    auto first = mount.open_sync("/first", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(first));

    auto second = mount.open_sync("/second", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(second));

    long error = 0;

    auto third = mount.open_sync("/third", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, &error);

    ASTIA_CHECK(!static_cast<bool>(third));
    ASTIA_CHECK(error == -ENOSPC);

    long missing_error = 0;

    auto missing = mount.open_sync("/missing", 0, &missing_error);

    ASTIA_CHECK(!static_cast<bool>(missing));
    ASTIA_CHECK(missing_error == -ENOENT);

    ASTIA_CHECK(mount.mkdir_sync("/fourth", directory_attributes()) == -ENOSPC);
}

ASTIA_TEST(tmpfs_mount_source_selects_the_node_budget) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs type;

    astia::fs::mount* default_mount = type.mount(nullptr);

    ASTIA_CHECK(default_mount != nullptr);
    type.destroy_mount(default_mount);

    astia::fs::mount* limited = type.mount("nodes=2");

    ASTIA_CHECK(limited != nullptr);

    if (limited == nullptr)
        return;

    auto* budget = static_cast<astia::fs::filesystems::tmpfs_mount*>(limited);

    long error = 0;

    ASTIA_CHECK(static_cast<bool>(budget->open_sync("/one", ASTIA_AIO_O_CREAT, &error)));
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(static_cast<bool>(budget->open_sync("/two", ASTIA_AIO_O_CREAT, &error)));

    ASTIA_CHECK(
        !static_cast<bool>(budget->open_sync("/three", ASTIA_AIO_O_CREAT, &error)));
    ASTIA_CHECK(error == -ENOSPC);

    type.destroy_mount(limited);

    ASTIA_CHECK(type.mount("nodes=0") == nullptr);
    ASTIA_CHECK(type.mount("capacity=2") == nullptr);
}

ASTIA_TEST(tmpfs_default_node_budget_is_not_capped) {
    astia::fs::set_default_tmpfs_nodes(8192);

    ASTIA_CHECK(astia::fs::default_tmpfs_nodes() == 8192);

    astia::fs::set_default_tmpfs_nodes(0);

    ASTIA_CHECK(astia::fs::default_tmpfs_nodes() == astia::fs::max_nodes);
}

ASTIA_TEST(tmpfs_mount_source_accepts_any_node_count) {
    astia::u32 capacity = 0;

    ASTIA_CHECK(
        astia::fs::filesystems::tmpfs_detail::source_capacity("nodes=8192", capacity));
    ASTIA_CHECK(capacity == 8192);

    capacity = 0;

    ASTIA_CHECK(astia::fs::filesystems::tmpfs_detail::source_capacity("nodes=99999999999",
                                                                      capacity));
    ASTIA_CHECK(capacity == ~astia::u32{0});

    ASTIA_CHECK(
        !astia::fs::filesystems::tmpfs_detail::source_capacity("nodes=0", capacity));
}

ASTIA_TEST(tmpfs_entry_table_spans_chunks) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    // Past the inline budget the table gains whole chunks, so this walks
    // more than one chunk and every slot must resolve to its own entry.
    char path[32];

    astia::u32 index = 0;

    for (; index < 600; ++index) {
        std::snprintf(path, sizeof path, "/chunk-%u", index);

        long error = 0;

        if (!mount.open_sync(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, &error) ||
            error != 0)
            break;
    }

    ASTIA_CHECK(index == 600);

    for (astia::u32 check = 0; check < index; ++check) {
        std::snprintf(path, sizeof path, "/chunk-%u", check);

        ASTIA_CHECK(mount.node_type_sync(path) == astia::fs::directory_reg);
    }
}

ASTIA_TEST(tmpfs_default_mount_grows_on_demand) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs type;

    astia::fs::mount* mounted = type.mount(nullptr);

    ASTIA_CHECK(mounted != nullptr);

    if (mounted == nullptr)
        return;

    auto* mount = static_cast<astia::fs::filesystems::tmpfs_mount*>(mounted);

    // The default mount is not a fixed 32-node budget: it grows in chunks.
    char path[32];

    astia::u32 index = 0;

    for (; index < 300; ++index) {
        std::snprintf(path, sizeof path, "/grow-%u", index);

        long error = 0;

        if (!mount->open_sync(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, &error))
            break;
    }

    ASTIA_CHECK(index == 300);

    type.destroy_mount(mounted);
}

ASTIA_TEST(tmpfs_open_rejects_directory_create_combination) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/d", directory_attributes()) == 0);

    long error = 0;

    ASTIA_CHECK(!mount.open_sync("/d/missing", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_DIRECTORY,
                                 &error));
    ASTIA_CHECK(error == -EINVAL);

    error = 0;

    ASTIA_CHECK(
        !mount.open_sync("/d", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_DIRECTORY, &error));
    ASTIA_CHECK(error == -EINVAL);

    ASTIA_CHECK(mount.open_sync("/d", ASTIA_AIO_O_DIRECTORY));
    ASTIA_CHECK(mount.open_sync("/d/created", ASTIA_AIO_O_CREAT));
}

ASTIA_TEST(tmpfs_node_path_follows_a_directory_rename) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/a", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/a/child", directory_attributes()) == 0);

    const astia::u64 inode = mount.node_inode("/a");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/a", "/b") == 0);

    char path[astia::fs::path_max]{};

    ASTIA_CHECK(mount.node_path(inode, path, sizeof path) == 0);
    ASTIA_CHECK(std::strcmp(path, "/b") == 0);

    ASTIA_CHECK(mount.node_path(0, path, sizeof path) == 0);
    ASTIA_CHECK(std::strcmp(path, "/") == 0);

    ASTIA_CHECK(mount.node_path(~astia::u64{0}, path, sizeof path) == -ENOENT);

    char small[2];

    ASTIA_CHECK(mount.node_path(inode, small, sizeof small) == -ENAMETOOLONG);
}

ASTIA_TEST(tmpfs_rename_verified_moves_only_the_checked_node) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/src", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/dst", directory_attributes()) == 0);
    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/src/original", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY)));

    const astia::u64 inode = mount.node_inode("/src/original");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/src/original", "/src/checked") == 0);
    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/src/original", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY)));

    ASTIA_CHECK(mount.node_inode("/src/original") != inode);
    ASTIA_CHECK(mount.rename_verified_sync("/src/original", "/dst/moved", inode) ==
                -EAGAIN);
    ASTIA_CHECK(mount.node_type_sync("/dst/moved") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/src/original") == astia::fs::directory_reg);
    ASTIA_CHECK(mount.rename_verified_sync("/src/checked", "/dst/moved", inode) == 0);
    ASTIA_CHECK(mount.node_type_sync("/src/checked") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_type_sync("/dst/moved") == astia::fs::directory_reg);
}

ASTIA_TEST(tmpfs_rename_missing_source_onto_itself_is_enoent) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.rename_sync("/missing", "/missing") == -ENOENT);
    ASTIA_CHECK(mount.rename_sync("/no-parent/missing", "/no-parent/missing") == -ENOENT);
    ASTIA_CHECK(mount.rename_verified_sync("/missing", "/missing", 0) == -ENOENT);
    ASTIA_CHECK(mount.rename_verified_sync("/missing", "/missing", 42) == -ENOENT);
}

ASTIA_TEST(tmpfs_rename_existing_file_onto_itself_keeps_the_node) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    long error = 0;

    auto file = mount.open_sync("/same", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, &error);

    ASTIA_CHECK(file);
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(file->write("payload", 7, 0) == 7);

    const astia::u64 inode = mount.node_inode("/same");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/same", "/same") == 0);
    ASTIA_CHECK(mount.node_inode("/same") == inode);
    ASTIA_CHECK(mount.node_type_sync("/same") == astia::fs::directory_reg);

    char readback[8]{};

    ASTIA_CHECK(file->read(readback, 7, 0) == 7);
    ASTIA_CHECK(std::strcmp(readback, "payload") == 0);

    ASTIA_CHECK(mount.rename_verified_sync("/same", "/same", inode) == 0);
    ASTIA_CHECK(mount.rename_verified_sync("/same", "/same", inode + 1) == -EAGAIN);
    ASTIA_CHECK(mount.node_inode("/same") == inode);
}

ASTIA_TEST(tmpfs_rename_symlink_onto_itself_is_a_noop) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.symlink_sync("/target", "/link", symlink_attributes()) == 0);

    const astia::u64 inode = mount.node_inode("/link");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/link", "/link") == 0);
    ASTIA_CHECK(mount.node_type_sync("/link") == astia::fs::directory_lnk);
    ASTIA_CHECK(mount.node_inode("/link") == inode);
    ASTIA_CHECK(mount.rename_verified_sync("/link", "/link", inode) == 0);

    char target[64]{};

    ASTIA_CHECK(mount.readlink_sync("/link", target, sizeof target) == 7);
    ASTIA_CHECK(std::strcmp(target, "/target") == 0);
    ASTIA_CHECK(mount.rename_sync("/missing-link", "/missing-link") == -ENOENT);
}

ASTIA_TEST(tmpfs_rename_directory_onto_itself_is_a_noop) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/dir", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/dir/child", directory_attributes()) == 0);

    const astia::u64 inode = mount.node_inode("/dir");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/dir", "/dir") == 0);
    ASTIA_CHECK(mount.node_inode("/dir") == inode);
    ASTIA_CHECK(mount.node_type_sync("/dir") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_type_sync("/dir/child") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.rename_verified_sync("/dir", "/dir", inode) == 0);
}

ASTIA_TEST(tmpfs_rename_overlong_descendant_keeps_the_destination) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/src", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/src/child", directory_attributes()) == 0);

    char destination[astia::fs::path_max + 1]{};

    long_path(destination, astia::fs::path_max - 2, 'd');

    ASTIA_CHECK(mount.mkdir_sync(destination, directory_attributes()) == 0);

    const astia::u64 source_inode      = mount.node_inode("/src");
    const astia::u64 destination_inode = mount.node_inode(destination);

    ASTIA_CHECK(source_inode != 0);
    ASTIA_CHECK(destination_inode != 0);

    ASTIA_CHECK(mount.rename_sync("/src", destination) == -ENAMETOOLONG);
    ASTIA_CHECK(mount.rename_verified_sync("/src", destination, source_inode) ==
                -ENAMETOOLONG);

    ASTIA_CHECK(mount.node_type_sync("/src") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_type_sync("/src/child") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_inode("/src") == source_inode);
    ASTIA_CHECK(mount.node_type_sync(destination) == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_inode(destination) == destination_inode);
}

ASTIA_TEST(tmpfs_rename_overlong_destination_keeps_the_replaced_file) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto source = mount.open_sync("/source", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    ASTIA_CHECK(source);
    ASTIA_CHECK(source->write("source", 6, 0) == 6);

    auto destination =
        mount.open_sync("/destination", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    ASTIA_CHECK(destination);
    ASTIA_CHECK(destination->write("keep", 4, 0) == 4);

    const astia::u64 destination_inode = mount.node_inode("/destination");

    char overlong[astia::fs::path_max + 1]{};

    long_path(overlong, astia::fs::path_max, 'x');

    ASTIA_CHECK(mount.rename_sync("/source", overlong) == -ENAMETOOLONG);
    ASTIA_CHECK(mount.node_type_sync("/source") == astia::fs::directory_reg);
    ASTIA_CHECK(mount.node_inode("/destination") == destination_inode);

    char readback[8]{};

    ASTIA_CHECK(destination->read(readback, 4, 0) == 4);
    ASTIA_CHECK(std::strcmp(readback, "keep") == 0);
}

ASTIA_TEST(tmpfs_rename_replaces_an_empty_destination_directory) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/from", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/from/child", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/onto", directory_attributes()) == 0);

    const astia::u64 from_inode = mount.node_inode("/from");
    const astia::u64 onto_inode = mount.node_inode("/onto");

    ASTIA_CHECK(from_inode != 0);
    ASTIA_CHECK(onto_inode != 0);
    ASTIA_CHECK(from_inode != onto_inode);
    ASTIA_CHECK(mount.rename_sync("/from", "/onto") == 0);

    ASTIA_CHECK(mount.node_inode("/onto") == from_inode);
    ASTIA_CHECK(mount.node_type_sync("/onto/child") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_type_sync("/from") == astia::fs::directory_unknown);
    ASTIA_CHECK(mount.node_inode("/from") == 0);
}

ASTIA_TEST(tmpfs_rename_refuses_a_non_empty_destination_without_touching_it) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/full-source", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/full-source/child", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/full-destination", directory_attributes()) == 0);

    auto kept =
        mount.open_sync("/full-destination/keep", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    ASTIA_CHECK(kept);
    ASTIA_CHECK(kept->write("keep", 4, 0) == 4);

    const astia::u64 kept_inode = mount.node_inode("/full-destination/keep");

    ASTIA_CHECK(mount.rename_sync("/full-source", "/full-destination") == -ENOTEMPTY);
    ASTIA_CHECK(mount.node_type_sync("/full-source") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_type_sync("/full-source/child") == astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_inode("/full-destination/keep") == kept_inode);

    char readback[8]{};

    ASTIA_CHECK(kept->read(readback, 4, 0) == 4);
    ASTIA_CHECK(std::strcmp(readback, "keep") == 0);
}

ASTIA_TEST(tmpfs_rename_commits_after_validation_without_allocating) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/alloc-source", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/alloc-source/child", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/alloc-destination", directory_attributes()) == 0);

    const astia::u64 source_inode = mount.node_inode("/alloc-source");

    ASTIA_CHECK(source_inode != 0);

    astia_test::fail_next_allocation();

    ASTIA_CHECK(mount.rename_sync("/alloc-source", "/alloc-destination") == 0);
    ASTIA_CHECK(mount.node_inode("/alloc-destination") == source_inode);
    ASTIA_CHECK(mount.node_type_sync("/alloc-destination/child") ==
                astia::fs::directory_dir);
    ASTIA_CHECK(mount.node_type_sync("/alloc-source") == astia::fs::directory_unknown);

    auto* probe = new (std::nothrow) char[1];

    ASTIA_CHECK(probe == nullptr);
    delete[] probe;
}

ASTIA_TEST(fs_rename_missing_path_onto_itself_is_enoent) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/self-missing", false);

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/self-missing", "/tmp/self-missing") ==
                -ENOENT);

    const astia::fs::node_identity expected =
        astia::fs::node_identity_of_sync("/tmp/self-missing");

    ASTIA_CHECK(astia::fs::rename_path_verified_sync(
                    "/tmp/self-missing", "/tmp/self-missing", expected) == -ENOENT);
}

ASTIA_TEST(fs_rename_existing_path_onto_itself_keeps_the_node) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/self-existing", false);

    auto file = astia::fs::open_creating_sync("/tmp/self-existing",
                                              ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, {});

    ASTIA_CHECK(file);
    ASTIA_CHECK(file->write("memory", 6, 0) == 6);

    const astia::fs::node_identity expected =
        astia::fs::node_identity_of_sync("/tmp/self-existing");

    ASTIA_CHECK(expected.inode != 0);
    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/self-existing", "/tmp/self-existing") ==
                0);
    ASTIA_CHECK(astia::fs::rename_path_verified_sync(
                    "/tmp/self-existing", "/tmp/self-existing", expected) == 0);
    ASTIA_CHECK(astia::fs::node_inode("/tmp/self-existing") == expected.inode);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/self-existing") ==
                astia::fs::directory_reg);

    char readback[7]{};

    ASTIA_CHECK(file->read(readback, 6, 0) == 6);
    ASTIA_CHECK(std::strcmp(readback, "memory") == 0);

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/self-existing", false) == 0);
}

ASTIA_TEST(fs_rename_rejects_a_destination_on_another_mount) {
    initialize_filesystem();

    (void) astia::fs::unmount_type("/tmp/exdev-mount");
    (void) astia::fs::remove_path_sync("/tmp/exdev-mount/dest", false);
    (void) astia::fs::remove_path_sync("/tmp/exdev-source", false);
    (void) astia::fs::remove_path_sync("/tmp/exdev-mount", true);

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/exdev-mount", directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::mount_type("tmpfs", "/tmp/exdev-mount") == 0);
    ASTIA_CHECK(static_cast<bool>(astia::fs::open_creating_sync(
        "/tmp/exdev-source", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {})));

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/exdev-source",
                                            "/tmp/exdev-mount/dest") == -EXDEV);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/exdev-mount") == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/exdev-source", false) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/exdev-mount", true) == 0);
}

ASTIA_TEST(fs_directory_path_follows_a_renamed_open_directory) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/dirfd-before/marker", false);
    (void) astia::fs::remove_path_sync("/tmp/dirfd-after/child", true);
    (void) astia::fs::remove_path_sync("/tmp/dirfd-after", true);
    (void) astia::fs::remove_path_sync("/tmp/dirfd-before", true);

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/dirfd-before", directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/dirfd-before/child",
                                               directory_attributes()) == 0);

    auto directory = astia::fs::open_directory("/tmp/dirfd-before");

    ASTIA_CHECK(directory);

    char path[astia::fs::path_max]{};

    ASTIA_CHECK(astia::fs::directory_path(*directory, path, sizeof path) == 0);
    ASTIA_CHECK(std::strcmp(path, "/tmp/dirfd-before") == 0);

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/dirfd-before", "/tmp/dirfd-after") ==
                0);

    ASTIA_CHECK(astia::fs::directory_path(*directory, path, sizeof path) == 0);
    ASTIA_CHECK(std::strcmp(path, "/tmp/dirfd-after") == 0);

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/dirfd-before", directory_attributes()) == 0);
    ASTIA_CHECK(static_cast<bool>(astia::fs::open_creating_sync(
        "/tmp/dirfd-before/marker", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {})));

    ASTIA_CHECK(astia::fs::directory_path(*directory, path, sizeof path) == 0);
    ASTIA_CHECK(std::strcmp(path, "/tmp/dirfd-after") == 0);

    char name[256]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "child") == 0);

    char small[3];

    ASTIA_CHECK(astia::fs::directory_path(*directory, small, sizeof small) ==
                -ENAMETOOLONG);

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/dirfd-before/marker", false) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/dirfd-before", true) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/dirfd-after/child", true) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/dirfd-after", true) == 0);
}

ASTIA_TEST(fs_directory_path_rejects_an_unlinked_open_directory) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/dirfd-gone", true);

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/dirfd-gone", directory_attributes()) == 0);

    auto directory = astia::fs::open_directory("/tmp/dirfd-gone");

    ASTIA_CHECK(directory);

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/dirfd-gone", true) == 0);

    char path[astia::fs::path_max]{};

    ASTIA_CHECK(astia::fs::directory_path(*directory, path, sizeof path) == -ENOENT);
}

ASTIA_TEST(fs_readdir_reports_not_a_directory_for_a_regular_file) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/readdir-plain", false);

    auto file = astia::fs::open_creating_sync("/tmp/readdir-plain",
                                              ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {});

    ASTIA_CHECK(file);

    char name[64]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/readdir-plain", 0, name, sizeof name,
                                               &type, nullptr) == -ENOTDIR);

    ASTIA_CHECK(astia::fs::read_directory_sync(file, 0, name, sizeof name, &type,
                                               nullptr) == -ENOTDIR);

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-plain", false) == 0);
}

ASTIA_TEST(fs_readdir_reports_a_first_call_backend_error) {
    mount_fault_directory(2, 0);

    char name[16]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 0, name, sizeof name, &type,
                                               nullptr) == -EIO);

    auto directory = astia::fs::open_directory("/tmp/fault");

    ASTIA_CHECK(directory);

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type,
                                               nullptr) == -EIO);

    directory = {};

    unmount_fault_directory();
}

ASTIA_TEST(fs_readdir_returns_entries_then_reports_the_backend_error) {
    mount_fault_directory(2, 2);

    char name[16]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    astia::u64 inode = 0;

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 0, name, sizeof name, &type,
                                               &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "first") == 0);
    ASTIA_CHECK(type == astia::fs::directory_reg);
    ASTIA_CHECK(inode == 1);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 1, name, sizeof name, &type,
                                               &inode) == 1);
    ASTIA_CHECK(std::strcmp(name, "second") == 0);
    ASTIA_CHECK(inode == 2);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 2, name, sizeof name, &type,
                                               nullptr) == -EIO);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 3, name, sizeof name, &type,
                                               nullptr) == -EIO);

    auto directory = astia::fs::open_directory("/tmp/fault");

    ASTIA_CHECK(directory);

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "first") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 2, name, sizeof name, &type,
                                               nullptr) == -EIO);

    directory = {};

    unmount_fault_directory();
}

ASTIA_TEST(fs_readdir_reports_end_of_directory_as_success) {
    mount_fault_directory(2, fault_directory_mount::no_failure);

    char name[16]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "first") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 1, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "second") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 2, name, sizeof name, &type,
                                               nullptr) == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fault", 3, name, sizeof name, &type,
                                               nullptr) == 0);

    unmount_fault_directory();
}

ASTIA_TEST(tmpfs_readdir_node_follows_a_renamed_directory) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/moved", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/moved/child", directory_attributes()) == 0);

    const astia::u64 inode = mount.node_inode("/moved");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.rename_sync("/moved", "/target") == 0);

    ASTIA_CHECK(mount.mkdir_sync("/moved", directory_attributes()) == 0);
    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/moved/replacement", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY)));

    char name[256]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(
        mount.read_directory_node_sync(inode, 0, name, sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "child") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);

    ASTIA_CHECK(
        mount.read_directory_node_sync(inode, 1, name, sizeof name, &type, nullptr) == 0);

    ASTIA_CHECK(
        mount.read_directory_sync("/moved", 0, name, sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "replacement") == 0);
}

ASTIA_TEST(fs_readdir_fd_uses_the_bound_directory_not_the_path) {
    mount_identity_directory();

    auto directory = astia::fs::open_directory("/tmp/identity");

    ASTIA_CHECK(directory);

    char name[64]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "original") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 1, name, sizeof name, &type,
                                               nullptr) == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/identity", 0, name, sizeof name,
                                               &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "replacement") == 0);

    directory = {};

    unmount_identity_directory();
}

ASTIA_TEST(fs_readdir_fd_ignores_a_replacement_directory) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/readdir-replaced/child", false);
    (void) astia::fs::remove_path_sync("/tmp/readdir-replaced", true);

    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/readdir-replaced",
                                               directory_attributes()) == 0);

    auto directory = astia::fs::open_directory("/tmp/readdir-replaced");

    ASTIA_CHECK(directory);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-replaced", true) == 0);
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/readdir-replaced",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(static_cast<bool>(astia::fs::open_creating_sync(
        "/tmp/readdir-replaced/child", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {})));

    char name[64]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    const long rc =
        astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type, nullptr);

    ASTIA_CHECK(rc <= 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/readdir-replaced", 0, name,
                                               sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "child") == 0);

    directory = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-replaced/child", false) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-replaced", true) == 0);
}

ASTIA_TEST(fs_readdir_fd_keeps_entries_after_the_name_is_reused) {
    initialize_filesystem();

    (void) astia::fs::remove_path_sync("/tmp/readdir-moved/replacement", false);
    (void) astia::fs::remove_path_sync("/tmp/readdir-moved-next/original", true);
    (void) astia::fs::remove_path_sync("/tmp/readdir-moved-next", true);
    (void) astia::fs::remove_path_sync("/tmp/readdir-moved", true);

    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/readdir-moved",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/readdir-moved/original",
                                               directory_attributes()) == 0);

    auto directory = astia::fs::open_directory("/tmp/readdir-moved");

    ASTIA_CHECK(directory);
    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/readdir-moved",
                                            "/tmp/readdir-moved-next") == 0);

    ASTIA_CHECK(astia::fs::make_directory_sync("/tmp/readdir-moved",
                                               directory_attributes()) == 0);
    ASTIA_CHECK(static_cast<bool>(astia::fs::open_creating_sync(
        "/tmp/readdir-moved/replacement", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {})));

    char name[64]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(astia::fs::read_directory_sync(directory, 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "original") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/readdir-moved", 0, name, sizeof name,
                                               &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "replacement") == 0);

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/readdir-moved-next", 0, name,
                                               sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "original") == 0);

    directory = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-moved/replacement", false) ==
                0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-moved", true) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-moved-next/original", true) ==
                0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/readdir-moved-next", true) == 0);
}

ASTIA_TEST(tmpfs_readdir_reports_fifo_entries) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/fifos", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkfifo_sync("/fifos/control", fifo_attributes(0640)) == 0);

    const astia::u64 inode = mount.node_inode("/fifos/control");

    ASTIA_CHECK(inode != 0);

    char name[256]{};

    astia::fs::file_type type = astia::fs::directory_unknown;

    ASTIA_CHECK(
        mount.read_directory_sync("/fifos", 0, name, sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "control") == 0);
    ASTIA_CHECK(type == astia::fs::directory_fifo);

    ASTIA_CHECK(mount.read_directory_node_sync(mount.node_inode("/fifos"), 0, name,
                                               sizeof name, &type, nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "control") == 0);
    ASTIA_CHECK(type == astia::fs::directory_fifo);
}

ASTIA_TEST(tmpfs_truncate_rejects_directory_node) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/trunc-dir", directory_attributes()) == 0);

    long error = 0;

    auto directory = mount.open_sync("/trunc-dir", ASTIA_AIO_O_DIRECTORY, &error);

    ASTIA_CHECK(directory);
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(directory->truncate_sync(0) == -EISDIR);
}

ASTIA_TEST(tmpfs_truncate_regular_file_grows_and_shrinks) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    long error = 0;

    auto file = mount.open_sync("/data", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, &error);

    ASTIA_CHECK(file);
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(file->truncate_sync(16) == 0);
    ASTIA_CHECK(file->size() == 16);
    ASTIA_CHECK(file->truncate_sync(3) == 0);
    ASTIA_CHECK(file->size() == 3);
}

ASTIA_TEST(tmpfs_truncate_rejects_fifo_node) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkfifo_sync("/control", fifo_attributes(0644)) == 0);

    long error = 0;

    auto fifo = mount.open_sync("/control", ASTIA_AIO_O_RDWR, &error);

    ASTIA_CHECK(fifo);
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(fifo->truncate_sync(0) == -EINVAL);
}

ASTIA_TEST(tmpfs_open_write_directory_is_eisdir) {
    initialize_filesystem();

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/trunc-open", directory_attributes()) == 0);

    long error = 0;

    ASTIA_CHECK(!astia::fs::open("/tmp/trunc-open", ASTIA_AIO_O_WRONLY, &error));
    ASTIA_CHECK(error == -EISDIR);

    error = 0;

    ASTIA_CHECK(!astia::fs::open("/tmp/trunc-open",
                                 ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_TRUNC, &error));
    ASTIA_CHECK(error == -EISDIR);

    auto directory = astia::fs::open("/tmp/trunc-open", ASTIA_AIO_O_RDONLY, &error);

    ASTIA_CHECK(directory);
    ASTIA_CHECK(directory->truncate_sync(0) == -EISDIR);

    directory = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/trunc-open", true) == 0);
}
