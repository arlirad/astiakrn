#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>

#include "../../modules/devfs/devfs.hpp"
#include "arena.hpp"
#include "test.hpp"

namespace {
    alignas(16) astia::u8 devfs_permissions_heap_storage[256 * 1024];

    astia::u32 caller_euid = 0;
    astia::u32 caller_egid = 0;

    constexpr char default_block_path[]  = "/dev/testblk";
    constexpr char explicit_block_path[] = "/dev/testblk-explicit";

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

        registered = true;
    }

    void set_caller(astia::u32 uid, astia::u32 gid) {
        caller_euid = uid;
        caller_egid = gid;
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
    ASTIA_CHECK(astia::fs::node_type(default_block_path) == astia::fs::file_type::block);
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

    char byte = 0;

    ASTIA_CHECK(readonly->write(&byte, 1) == -EBADF);
    ASTIA_CHECK(writeonly->read(&byte, 1) == -EBADF);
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
