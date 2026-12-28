#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>
#include <astia/strings.hpp>

#include "../../modules/devfs/devfs.hpp"
#include "arena.hpp"
#include "test.hpp"
using astia::operator""_kib;

namespace {
    alignas(16) astia::u8 devfs_permissions_heap_storage[256_kib];

    astia::u32 caller_euid = 0;
    astia::u32 caller_egid = 0;

    constexpr char default_block_path[]    = "/dev/testblk";
    constexpr char explicit_block_path[]   = "/dev/testblk-explicit";
    constexpr char dri_directory_path[]    = "/dev/dri";
    constexpr char dri_node_path[]         = "/dev/dri/renderD128";
    constexpr char nested_directory_path[] = "/dev/dri/sub";
    constexpr char nested_node_path[]      = "/dev/dri/sub/aux0";

    bool no_mapping(astia::u64, astia::u64) {
        return true;
    }

    class test_block_device final : public astia::dev::blk::blkdev {
        public:
        explicit test_block_device(const char* name) : blkdev(name, 4096, 512) {}

        protected:
        long read_blocks(void* buffer, astia::u32 length, astia::u64) override {
            if (buffer != nullptr)
                __builtin_memset(buffer, 0, length);

            return length;
        }

        long write_blocks(const void*, astia::u32 length, astia::u64) override {
            return length;
        }
    };

    test_block_device default_device{"testblk"};
    test_block_device explicit_device{"testblk-explicit"};

    astia::dev::device_file default_file{&default_device};
    astia::u32              per_open_created   = 0;
    astia::u32              per_open_destroyed = 0;

    class per_open_file final : public astia::fs::file {
        public:
        explicit per_open_file(astia::u32 flags = 0) : _flags(flags) {}

        ~per_open_file() override {
            if (_flags != 0xFFFFu)
                ++per_open_destroyed;
        }

        astia::mm::shptr<astia::fs::file> open_instance(astia::u32 flags) override {
            auto instance = astia::mm::share<per_open_file>(flags);

            if (instance)
                ++per_open_created;

            return instance;
        }

        astia::u32 flags() const {
            return _flags;
        }

        private:
        astia::u32 _flags = 0;
    };

    per_open_file           per_open_prototype{0xFFFFu};
    astia::dev::device_file explicit_file{&explicit_device,
                                          astia::fs::file_permissions{0640},
                                          astia::uid_t{7}, astia::gid_t{8}};

    astia::fs::filesystems::devfs       devfs_type;
    astia::fs::filesystems::devfs_mount devfs_mount;

    void initialize_runtime() {
        static bool initialized = false;
        if (initialized)
            return;

        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(devfs_permissions_heap_storage,
                                   sizeof devfs_permissions_heap_storage, no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());
        ASTIA_CHECK(astia::fs::init());
        devfs_type.attach(&devfs_mount);
        ASTIA_CHECK(astia::fs::register_type(&devfs_type) == 0);
        ASTIA_CHECK(astia::fs::mount_type("devfs", "/dev") == 0);
        ASTIA_CHECK(astia::fs::activate_device_namespace() == 0);

        initialized = true;
    }

    void register_devices() {
        static bool registered = false;
        if (registered)
            return;

        astia::fs::device_node_handle handle{};

        astia::fs::device_node_descriptor descriptor{};

        descriptor.node = astia::mm::shptr<astia::fs::file>::borrowed(&default_file);
        descriptor.type = astia::fs::file_type::block;
        descriptor.permissions = astia::fs::default_block_device_permissions;

        descriptor.name = default_block_path + 5;

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        descriptor.name = explicit_block_path + 5;
        descriptor.node = astia::mm::shptr<astia::fs::file>::borrowed(&explicit_file);
        descriptor.permissions = astia::fs::file_permissions{0640};
        descriptor.uid         = astia::uid_t{7};
        descriptor.gid         = astia::gid_t{8};

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        descriptor.name        = dri_directory_path + 5;
        descriptor.node        = {};
        descriptor.type        = astia::fs::file_type::directory;
        descriptor.permissions = astia::fs::file_permissions{0755};
        descriptor.uid         = {};
        descriptor.gid         = {};

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        descriptor.name = nested_directory_path + 5;

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        descriptor.name = dri_node_path + 5;
        descriptor.node = astia::mm::shptr<astia::fs::file>::borrowed(&default_file);
        descriptor.type = astia::fs::file_type::character;
        descriptor.permissions = astia::fs::file_permissions{0600};

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        descriptor.name = nested_node_path + 5;

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        registered = true;
    }

    void set_caller(astia::u32 uid, astia::u32 gid) {
        caller_euid = uid;
        caller_egid = gid;
    }

    astia::fs::device_node_handle register_device(const char* name, astia::fs::file* node,
                                                  astia::fs::file_type        type,
                                                  astia::fs::file_permissions permissions,
                                                  astia::uid_t                uid = {},
                                                  astia::gid_t                gid = {}) {
        astia::fs::device_node_descriptor descriptor{};

        descriptor.name        = name;
        descriptor.node        = astia::mm::shptr<astia::fs::file>::borrowed(node);
        descriptor.type        = type;
        descriptor.permissions = permissions;
        descriptor.uid         = uid;
        descriptor.gid         = gid;

        astia::fs::device_node_handle handle{};

        ASTIA_CHECK(astia::fs::register_device_node(descriptor, handle) == 0);

        return handle;
    }
} // namespace

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }

    void controlling_terminal(mm::shptr<fs::open_file>) {}
} // namespace astia::proc

namespace astia::fs {
    bool caller_can_access(file_mode mode, uid_t owner, gid_t group,
                           permission_bits want) {
        if (caller_euid == 0)
            return privileged_access(mode, want);

        if (caller_euid == static_cast<u32>(owner))
            return mode.owner_allows(want);

        if (caller_egid == static_cast<u32>(group))
            return mode.group_allows(want);

        return mode.other_allows(want);
    }
} // namespace astia::fs

ASTIA_TEST(registered_block_device_defaults_to_root_only) {
    initialize_runtime();
    register_devices();

    const astia::fs::file_mode mode = astia::fs::node_mode(default_block_path);

    ASTIA_CHECK(mode.is_block_device());
    ASTIA_CHECK(astia::fs::node_type_sync(default_block_path) ==
                astia::fs::file_type::block);
    ASTIA_CHECK(mode.permissions().raw() == 0600);
    ASTIA_CHECK(!mode.other_allows(astia::fs::permission_bits::read));
    ASTIA_CHECK(!mode.other_allows(astia::fs::permission_bits::write));
    ASTIA_CHECK(astia::fs::node_uid(default_block_path) == astia::uid_t{});
    ASTIA_CHECK(astia::fs::node_gid(default_block_path) == astia::gid_t{});
}

ASTIA_TEST(non_root_open_for_write_is_denied_with_eacces) {
    initialize_runtime();
    register_devices();

    set_caller(1000, 1000);

    long error = 0;

    ASTIA_CHECK(!astia::fs::open(default_block_path, ASTIA_AIO_O_WRONLY, &error));
    ASTIA_CHECK(error == -EACCES);

    error = 0;

    ASTIA_CHECK(!astia::fs::open(default_block_path, ASTIA_AIO_O_RDONLY, &error));
    ASTIA_CHECK(error == -EACCES);
}

ASTIA_TEST(root_opens_block_device_and_access_mode_is_enforced) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    auto readwrite = astia::fs::open(default_block_path, ASTIA_AIO_O_RDWR);
    auto readonly  = astia::fs::open(default_block_path, ASTIA_AIO_O_RDONLY);
    auto writeonly = astia::fs::open(default_block_path, ASTIA_AIO_O_WRONLY);

    ASTIA_CHECK(readwrite);
    ASTIA_CHECK(readonly);
    ASTIA_CHECK(writeonly);

    if (!readonly || !writeonly)
        return;

    char byte = 0;

    ASTIA_CHECK(readonly->write(&byte, 1) == -EBADF);
    ASTIA_CHECK(writeonly->read(&byte, 1) == -EBADF);
}

ASTIA_TEST(open_verified_binds_the_checked_device_registration) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    constexpr char path[] = "/dev/verify-normal";

    ASTIA_CHECK(register_device(path + 5, &default_file, astia::fs::file_type::block,
                                astia::fs::default_block_device_permissions)
                    .valid());

    const astia::fs::node_identity checked = astia::fs::node_identity_of_sync(path);

    ASTIA_CHECK(checked.device != 0);
    ASTIA_CHECK(checked.inode != 0);

    auto handle = astia::fs::open_verified_sync(path, ASTIA_AIO_O_RDONLY, checked);

    ASTIA_CHECK(handle);
}

ASTIA_TEST(open_verified_rejects_a_reregistered_device_with_eagain) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    constexpr char path[] = "/dev/verify-replaced";

    const auto first =
        register_device(path + 5, &default_file, astia::fs::file_type::block,
                        astia::fs::default_block_device_permissions);

    const astia::fs::node_identity checked = astia::fs::node_identity_of_sync(path);

    ASTIA_CHECK(astia::fs::unregister_device_node(first) == 0);

    const auto second = register_device(
        path + 5, &explicit_file, astia::fs::file_type::block,
        astia::fs::file_permissions{0640}, astia::uid_t{7}, astia::gid_t{8});

    const astia::fs::node_identity replacement = astia::fs::node_identity_of_sync(path);

    ASTIA_CHECK(replacement.inode != checked.inode);

    long error = 0;

    ASTIA_CHECK(
        !astia::fs::open_verified_sync(path, ASTIA_AIO_O_RDONLY, checked, &error));
    ASTIA_CHECK(error == -EAGAIN);

    astia::fs::device_node_info info{};

    ASTIA_CHECK(astia::fs::lookup_device_node(path + 5, info) == 0);
    ASTIA_CHECK(info.handle == second);
    ASTIA_CHECK(info.open_count == 0);

    ASTIA_CHECK(astia::fs::open_verified_sync(path, ASTIA_AIO_O_RDONLY, replacement));
}

ASTIA_TEST(open_verified_denies_access_to_the_bound_device) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    constexpr char path[] = "/dev/verify-denied";

    ASTIA_CHECK(register_device(path + 5, &explicit_file, astia::fs::file_type::block,
                                astia::fs::file_permissions{0640}, astia::uid_t{7},
                                astia::gid_t{8})
                    .valid());

    const astia::fs::node_identity checked = astia::fs::node_identity_of_sync(path);

    set_caller(1000, 1000);

    long error = 0;

    ASTIA_CHECK(
        !astia::fs::open_verified_sync(path, ASTIA_AIO_O_RDONLY, checked, &error));
    ASTIA_CHECK(error == -EACCES);

    astia::fs::device_node_info info{};

    ASTIA_CHECK(astia::fs::lookup_device_node(path + 5, info) == 0);
    ASTIA_CHECK(info.open_count == 0);
}

ASTIA_TEST(open_verified_ignores_reregistration_of_a_different_name) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    constexpr char stable_path[] = "/dev/verify-stable";
    constexpr char churn_path[]  = "/dev/verify-churn";

    ASTIA_CHECK(register_device(stable_path + 5, &default_file,
                                astia::fs::file_type::block,
                                astia::fs::default_block_device_permissions)
                    .valid());

    const astia::fs::node_identity checked =
        astia::fs::node_identity_of_sync(stable_path);

    const auto churn =
        register_device(churn_path + 5, &default_file, astia::fs::file_type::block,
                        astia::fs::default_block_device_permissions);

    ASTIA_CHECK(astia::fs::unregister_device_node(churn) == 0);

    ASTIA_CHECK(register_device(churn_path + 5, &default_file,
                                astia::fs::file_type::block,
                                astia::fs::default_block_device_permissions)
                    .valid());

    ASTIA_CHECK(astia::fs::open_verified_sync(stable_path, ASTIA_AIO_O_RDONLY, checked));
}

ASTIA_TEST(open_verified_reports_enoent_after_unregistration) {
    initialize_runtime();
    register_devices();

    set_caller(0, 0);

    constexpr char path[] = "/dev/verify-gone";

    const auto handle =
        register_device(path + 5, &default_file, astia::fs::file_type::block,
                        astia::fs::default_block_device_permissions);

    const astia::fs::node_identity checked = astia::fs::node_identity_of_sync(path);

    ASTIA_CHECK(astia::fs::unregister_device_node(handle) == 0);

    long error = 0;

    ASTIA_CHECK(
        !astia::fs::open_verified_sync(path, ASTIA_AIO_O_RDONLY, checked, &error));
    ASTIA_CHECK(error == -ENOENT);
}

ASTIA_TEST(registration_supplied_mode_and_owner_are_preserved) {
    initialize_runtime();
    register_devices();

    const astia::fs::file_mode mode = astia::fs::node_mode(explicit_block_path);

    ASTIA_CHECK(mode.is_block_device());
    ASTIA_CHECK(mode.permissions().raw() == 0640);
    ASTIA_CHECK(astia::fs::node_uid(explicit_block_path) == astia::uid_t{7});
    ASTIA_CHECK(astia::fs::node_gid(explicit_block_path) == astia::gid_t{8});

    set_caller(7, 8);

    ASTIA_CHECK(astia::fs::open(explicit_block_path, ASTIA_AIO_O_RDWR));

    set_caller(9, 9);

    long error = 0;

    ASTIA_CHECK(!astia::fs::open(explicit_block_path, ASTIA_AIO_O_RDWR, &error));
    ASTIA_CHECK(error == -EACCES);

    set_caller(0, 0);

    ASTIA_CHECK(astia::fs::open(explicit_block_path, ASTIA_AIO_O_RDONLY));
}

ASTIA_TEST(devfs_readdir_lists_special_and_registered_names) {
    initialize_runtime();
    register_devices();

    bool saw_tty    = false;
    bool saw_ptmx   = false;
    bool saw_pts    = false;
    bool saw_dri    = false;
    bool saw_blk    = false;
    bool saw_ex     = false;
    bool saw_nested = false;

    for (astia::u64 index = 0;; ++index) {
        char name[64]{};

        astia::fs::file_type type  = astia::fs::directory_unknown;
        astia::u64           inode = 0;

        const long rc = astia::fs::read_directory_sync("/dev", index, name, sizeof name,
                                                       &type, &inode);

        ASTIA_CHECK(rc >= 0);

        if (rc == 0)
            break;

        if (astia::string_equal(name, "tty")) {
            saw_tty = true;

            ASTIA_CHECK(type == astia::fs::directory_chr);
        }
        else if (astia::string_equal(name, "ptmx")) {
            saw_ptmx = true;

            ASTIA_CHECK(type == astia::fs::directory_chr);
        }
        else if (astia::string_equal(name, "pts")) {
            saw_pts = true;

            ASTIA_CHECK(type == astia::fs::directory_dir);
        }
        else if (astia::string_equal(name, "dri")) {
            saw_dri = true;

            ASTIA_CHECK(type == astia::fs::directory_dir);
            ASTIA_CHECK(inode != 0);
        }
        else if (astia::string_equal(name, "dri/renderD128") ||
                 astia::string_equal(name, "dri/sub") ||
                 astia::string_equal(name, "dri/sub/aux0")) {
            saw_nested = true;
        }
        else if (astia::string_equal(name, "testblk")) {
            saw_blk = true;

            ASTIA_CHECK(type == astia::fs::file_type::block);
            ASTIA_CHECK(inode != 0);
        }
        else if (astia::string_equal(name, "testblk-explicit")) {
            saw_ex = true;

            ASTIA_CHECK(type == astia::fs::file_type::block);
            ASTIA_CHECK(inode != 0);
        }
    }

    ASTIA_CHECK(saw_tty);
    ASTIA_CHECK(saw_ptmx);
    ASTIA_CHECK(saw_pts);
    ASTIA_CHECK(saw_dri);
    ASTIA_CHECK(!saw_nested);
    ASTIA_CHECK(saw_blk);
    ASTIA_CHECK(saw_ex);

    char child[16]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 0;

    ASTIA_CHECK(astia::fs::read_directory_sync("/dev/pts", 0, child, sizeof child, &type,
                                               &inode) == 0);
}

ASTIA_TEST(devfs_lists_registered_device_directories) {
    initialize_runtime();
    register_devices();
    set_caller(0, 0);

    const astia::fs::file_mode directory_mode = astia::fs::node_mode(dri_directory_path);

    ASTIA_CHECK(directory_mode.is_directory());
    ASTIA_CHECK(directory_mode.permissions().raw() == 0755);
    ASTIA_CHECK(astia::fs::node_type_sync(dri_directory_path) ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_type_sync(nested_directory_path) ==
                astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_inode(dri_directory_path) != 0);
    ASTIA_CHECK(astia::fs::node_type_sync(dri_node_path) ==
                astia::fs::file_type::character);

    bool saw_render = false;
    bool saw_sub    = false;
    bool saw_aux0   = false;

    for (astia::u64 index = 0;; ++index) {
        char name[64]{};

        astia::fs::file_type type  = astia::fs::directory_unknown;
        astia::u64           inode = 0;

        const long rc = astia::fs::read_directory_sync(dri_directory_path, index, name,
                                                       sizeof name, &type, &inode);

        ASTIA_CHECK(rc >= 0);

        if (rc == 0)
            break;

        if (astia::string_equal(name, "renderD128")) {
            saw_render = true;

            ASTIA_CHECK(type == astia::fs::file_type::character);
            ASTIA_CHECK(inode != 0);
        }
        else if (astia::string_equal(name, "sub")) {
            saw_sub = true;

            ASTIA_CHECK(type == astia::fs::directory_dir);
            ASTIA_CHECK(inode != 0);
        }
        else if (astia::string_equal(name, "aux0")) {
            saw_aux0 = true;
        }
    }

    ASTIA_CHECK(saw_render);
    ASTIA_CHECK(saw_sub);
    ASTIA_CHECK(!saw_aux0);

    char child[64]{};

    astia::fs::file_type type  = astia::fs::directory_unknown;
    astia::u64           inode = 0;

    ASTIA_CHECK(astia::fs::read_directory_sync(nested_directory_path, 0, child,
                                               sizeof child, &type, &inode) == 1);
    ASTIA_CHECK(astia::string_equal(child, "aux0"));
    ASTIA_CHECK(type == astia::fs::file_type::character);
    ASTIA_CHECK(astia::fs::read_directory_sync(nested_directory_path, 1, child,
                                               sizeof child, &type, &inode) == 0);

    long error = 0;

    ASTIA_CHECK(astia::fs::open(dri_node_path, ASTIA_AIO_O_RDONLY, &error));
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(astia::fs::open(nested_node_path, ASTIA_AIO_O_RDONLY, &error));
    ASTIA_CHECK(error == 0);
    ASTIA_CHECK(!astia::fs::open("/dev/dri/missing", ASTIA_AIO_O_RDONLY, &error));
    ASTIA_CHECK(error == -ENOENT);

    error = 0;

    ASTIA_CHECK(!astia::fs::open(dri_directory_path, ASTIA_AIO_O_RDONLY, &error));
    ASTIA_CHECK(error == -EISDIR);

    error = 0;

    ASTIA_CHECK(astia::fs::read_directory_sync("/dev/not-a-directory", 0, child,
                                               sizeof child, &type, &inode) == -ENOTDIR);
    ASTIA_CHECK(astia::fs::read_directory_sync(nested_node_path, 0, child, sizeof child,
                                               &type, &inode) == -ENOTDIR);
}

ASTIA_TEST(devfs_uses_per_open_file_instances) {
    initialize_runtime();
    register_devices();
    set_caller(0, 0);

    const auto handle =
        register_device("peropen", &per_open_prototype, astia::fs::file_type::character,
                        astia::fs::file_permissions{0600});

    per_open_created   = 0;
    per_open_destroyed = 0;

    auto first  = astia::fs::open("/dev/peropen", ASTIA_AIO_O_RDONLY);
    auto second = astia::fs::open("/dev/peropen", ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(first && second);
    ASTIA_CHECK(first->parent().get() != &per_open_prototype);
    ASTIA_CHECK(first->parent().get() != second->parent().get());
    ASTIA_CHECK(per_open_created == 2);

    auto* first_instance  = static_cast<per_open_file*>(first->parent().get());
    auto* second_instance = static_cast<per_open_file*>(second->parent().get());

    ASTIA_CHECK(first_instance->flags() == ASTIA_AIO_O_RDONLY);
    ASTIA_CHECK(second_instance->flags() == ASTIA_AIO_O_RDWR);

    auto shared = astia::mm::share<astia::fs::open_file>(*first);

    ASTIA_CHECK(shared && shared->parent().get() == first->parent().get());

    first = {};

    ASTIA_CHECK(per_open_destroyed == 0);

    shared = {};

    ASTIA_CHECK(per_open_destroyed == 1);

    second = {};

    ASTIA_CHECK(per_open_destroyed == 2);
    ASTIA_CHECK(astia::fs::unregister_device_node(handle) == 0);
}
