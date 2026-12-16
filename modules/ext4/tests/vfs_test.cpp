#include "arena.hpp"
#include "test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include <astia/fs.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
using astia::operator""_kib;

#include "ext4.hpp"

#include <cstring>

alignas(16) unsigned char ext4_test_heap_storage[256_kib];

#include <astia/dev/blk/blkdev.hpp>

#include "devfs.hpp"
#include "device_file.hpp"

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
}

namespace {
    astia::fs::creation_attributes directory_attributes() {
        return astia::fs::creation_attributes{astia::fs::file_permissions(0755),
                                              astia::uid_t{}, astia::gid_t{}};
    }

    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;

    class fake_blkdev final : public astia::dev::blk::blkdev {
        public:
        static constexpr u32 image_size = 32_kib;

        fake_blkdev() : blkdev("fake-ext4", image_size, 512) {
            make_valid_image();
        }

        void put16(u64 offset, u16 value) {
            _image[offset]     = static_cast<u8>(value);
            _image[offset + 1] = static_cast<u8>(value >> 8);
        }

        void put32(u64 offset, u32 value) {
            _image[offset]     = static_cast<u8>(value);
            _image[offset + 1] = static_cast<u8>(value >> 8);
            _image[offset + 2] = static_cast<u8>(value >> 16);
            _image[offset + 3] = static_cast<u8>(value >> 24);
        }

        void make_inode(u64 offset, u16 mode, u32 number, u32 block) {
            put16(offset, mode);
            put32(offset + 4, number == 12 ? 16 : 1024);
            put16(offset + 0x1A, 1);
            put32(offset + 0x20, 0x00080000);
            put32(offset + 0x64, 1);
            put16(offset + 0x28, 0xF30A);
            put16(offset + 0x2A, 1);
            put16(offset + 0x2C, 4);
            put16(offset + 0x38, 1);
            put16(offset + 0x3A, 0);
            put32(offset + 0x3C, block);
        }

        void make_symlink_sync(u64 offset, const char* target) {
            u32 length = 0;

            while (target[length] != '\0') {
                ++length;
            }

            put16(offset, 0120777);
            put32(offset + 4, length);
            put16(offset + 0x1A, 1);
            put32(offset + 0x64, 1);
            std::memcpy(_image + offset + 0x28, target, length);
        }

        void make_long_symlink(u64 offset, u32 block, u32 length) {
            put16(offset, 0120777);
            put32(offset + 4, length);
            put16(offset + 0x1A, 1);
            put32(offset + 0x28, block);
            put32(offset + 0x64, 1);
        }

        void make_valid_image() {
            std::memset(_image, 0, sizeof _image);
            put32(1024 + 0x00, 16);
            put32(1024 + 0x04, 32);
            put32(1024 + 0x14, 1);
            put32(1024 + 0x18, 0);
            put32(1024 + 0x20, 32);
            put32(1024 + 0x28, 16);
            put32(1024 + 0x4C, 1);
            put32(1024 + 0x54, 11);
            put16(1024 + 0x38, 0xEF53);
            put32(1024 + 0x60, 0x42);
            put16(1024 + 0x58, 128);
            put16(1024 + 0xFE, 32);
            put32(2048 + 0x08, 3);
            make_inode(3200, 040755, 2, 5);
            make_inode(4480, 0100644, 12, 6);
            make_symlink_sync(4608, "known.txt");
            make_long_symlink(4736, 7, 64);
            make_symlink_sync(4864, "loop2");
            make_symlink_sync(4992, "loop1");
            put32(5_kib, 2);
            put16(5_kib + 4, 12);

            _image[5_kib + 6] = 1;
            _image[5_kib + 7] = 2;
            _image[5_kib + 8] = '.';

            put32(5_kib + 12, 2);
            put16(5_kib + 16, 12);

            _image[5_kib + 18] = 2;
            _image[5_kib + 19] = 2;
            _image[5_kib + 20] = '.';
            _image[5_kib + 21] = '.';

            put32(5_kib + 24, 12);
            put16(5_kib + 28, 20);

            _image[5_kib + 30] = 9;
            _image[5_kib + 31] = 1;

            std::memcpy(_image + 5_kib + 32, "known.txt", 9);
            put32(5_kib + 44, 13);
            put16(5_kib + 48, 20);

            _image[5_kib + 50] = 5;
            _image[5_kib + 51] = 7;

            std::memcpy(_image + 5_kib + 52, "known", 5);
            put32(5_kib + 64, 14);
            put16(5_kib + 68, 20);

            _image[5_kib + 70] = 4;
            _image[5_kib + 71] = 7;

            std::memcpy(_image + 5_kib + 72, "long", 4);
            put32(5_kib + 84, 15);
            put16(5_kib + 88, 20);

            _image[5_kib + 90] = 5;
            _image[5_kib + 91] = 7;

            std::memcpy(_image + 5_kib + 92, "loop1", 5);
            put32(5_kib + 104, 16);
            put16(5_kib + 108, 920);

            _image[5_kib + 110] = 5;
            _image[5_kib + 111] = 7;

            std::memcpy(_image + 5_kib + 112, "loop2", 5);
            std::memcpy(_image + 6_kib, "hello from ext4\n", 16);

            for (u32 i = 0; i < 64; ++i) {
                _image[7_kib + i] = static_cast<u8>('a' + i % 26);
            }
        }

        void make_indexed_image() {
            make_valid_image();
            put32(1024 + 0x5C, 0x0020);
            put32(3200 + 0x04, 3_kib);
            put32(3200 + 0x20, 0x00081000);
            put16(3200 + 0x38, 3);
            put32(4480 + 0x3C, 8);
            std::memset(_image + 5_kib, 0, 3_kib);

            const u64 root = 5_kib;

            put32(root, 2);
            put16(root + 4, 12);

            _image[root + 6] = 1;
            _image[root + 7] = 2;
            _image[root + 8] = '.';

            put32(root + 12, 2);
            put16(root + 16, 1024 - 12);

            _image[root + 18]   = 2;
            _image[root + 19]   = 2;
            _image[root + 20]   = '.';
            _image[root + 21]   = '.';
            _image[root + 0x1C] = 1;
            _image[root + 0x1D] = 8;
            _image[root + 0x1E] = 1;

            put16(root + 0x20, 100);
            put16(root + 0x22, 1);
            put32(root + 0x24, 1);

            const u64 node = 6_kib;

            put16(node + 4, 1024);
            put16(node + 8, 100);
            put16(node + 0xA, 1);
            put32(node + 0xC, 2);

            const u64 leaf = 7_kib;

            put32(leaf, 12);
            put16(leaf + 4, 1024);

            _image[leaf + 6] = 9;
            _image[leaf + 7] = 1;

            std::memcpy(_image + leaf + 8, "known.txt", 9);
            std::memcpy(_image + 8_kib, "hello from ext4\n", 16);
        }

        void corrupt_magic() {
            put16(1024 + 0x38, 0);
        }

        void enable_journal() {
            put32(1024 + 0x5C, 0x0004);
        }

        u32 reads() const {
            return _reads;
        }

        protected:
        long read_blocks(void* buffer, u32 length, u64 offset) override {
            ++_reads;
            std::memcpy(buffer, _image + offset, length);
            return length;
        }

        private:
        u8  _image[image_size]{};
        u32 _reads = 0;
    };

    fake_blkdev                         fake_device;
    astia::dev::device_file             fake_file(&fake_device);
    astia::fs::filesystems::devfs       devfs_type;
    astia::fs::filesystems::devfs_mount devfs_mount;
    astia::fs::device_node_handle       fake_handle{};
    bool                                fake_registered = false;
    bool                                fake_mountpoint = false;

    bool no_mapping(u64, u64) {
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
        astia::mm::heap::configure(ext4_test_heap_storage, sizeof ext4_test_heap_storage,
                                   no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());
        ASTIA_CHECK(astia::fs::init());

        devfs_type.attach(&devfs_mount);
        ASTIA_CHECK(astia::fs::register_type(&devfs_type) == 0);
        ASTIA_CHECK(astia::fs::mount_type("devfs", "/dev") == 0);
        ASTIA_CHECK(astia::fs::activate_device_namespace() == 0);
        ASTIA_CHECK(astia::ext4::register_filesystem());

        initialized = true;
    }

    void mount_fixture(fake_blkdev& device, astia::dev::device_file& file) {
        if (!fake_registered) {
            astia::fs::device_node_descriptor descriptor{};

            descriptor.name        = "fake-ext4";
            descriptor.node        = astia::mm::shptr<astia::fs::file>::borrowed(&file);
            descriptor.type        = astia::fs::file_type::block;
            descriptor.permissions = astia::fs::file_permissions(0444);

            ASTIA_CHECK(astia::fs::register_device_node(descriptor, fake_handle) == 0);

            fake_registered = true;
        }

        if (!fake_mountpoint) {
            ASTIA_CHECK(
                astia::fs::make_directory_sync("/tmp/ext4", directory_attributes()) == 0);

            fake_mountpoint = true;
        }

        ASTIA_CHECK(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0);
        ASTIA_CHECK(device.reads() != 0);
    }
} // namespace

ASTIA_TEST(ext4_vfs_mount_read_stat_readdir_and_lifetime) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto known = astia::fs::open("/tmp/ext4/known.txt");

    ASTIA_CHECK(known);
    ASTIA_CHECK(known && known->sync() == -EROFS);

    char data[32]{};

    ASTIA_CHECK(known && known->read(data, sizeof data) == 16);
    ASTIA_CHECK(std::strcmp(data, "hello from ext4\n") == 0);

    auto link = astia::fs::open("/tmp/ext4/known");

    ASTIA_CHECK(link);
    ASTIA_CHECK(link && link->read(data, sizeof data) == 16);
    ASTIA_CHECK(std::strcmp(data, "hello from ext4\n") == 0);

    char canonical[astia::fs::path_max]{};

    ASTIA_CHECK(astia::fs::resolve_path_sync("/tmp/ext4/./known.txt", canonical,
                                             sizeof canonical) == 0);
    ASTIA_CHECK(std::strcmp(canonical, "/tmp/ext4/known.txt") == 0);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/ext4/known.txt") ==
                astia::fs::directory_reg);
    ASTIA_CHECK(astia::fs::node_mode("/tmp/ext4").permissions().raw() == 0755);
    ASTIA_CHECK(astia::raw_id(astia::fs::node_uid("/tmp/ext4/known.txt")) == 0);

    char name[32]{};

    astia::fs::file_type type{};

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/ext4", 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, ".") == 0 && type == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/ext4", 2, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "known.txt") == 0 && type == astia::fs::directory_reg);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/ext4", 3, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "known") == 0 && type == astia::fs::directory_lnk);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/ext4", 4, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "long") == 0 && type == astia::fs::directory_lnk);

    char long_target[65]{};

    ASTIA_CHECK(astia::fs::read_symlink_sync("/tmp/ext4/long", long_target,
                                             sizeof long_target) == 64);

    for (u32 i = 0; i < 64; ++i) {
        ASTIA_CHECK(long_target[i] == static_cast<char>('a' + i % 26));
    }

    ASTIA_CHECK(astia::fs::read_symlink_sync("/tmp/ext4/long", long_target, 64) ==
                -ENAMETOOLONG);

    char resolved[astia::fs::path_max]{};

    ASTIA_CHECK(astia::fs::resolve_path_sync("/tmp/ext4/loop1", resolved,
                                             sizeof resolved) == -ELOOP);
    ASTIA_CHECK(!astia::fs::open("/tmp/ext4/missing"));

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == -EBUSY);

    known = {};
    link  = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
}

ASTIA_TEST(block_device_file_unaligned_read_does_not_reenter_the_cache) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto device = astia::fs::open("/dev/fake-ext4", ASTIA_AIO_O_RDONLY);

    ASTIA_CHECK(device.get() != nullptr);

    if (!device)
        return;

    // Unaligned to the 512-byte device block: this goes through the shared
    // cache's coroutine merge, whose own block read must reach the raw
    // transfer instead of re-entering the synchronous cache at the bottom of
    // the submit path (which would spin on the busy entry it just created).
    u8 probe[100]{};

    ASTIA_CHECK(device->read(probe, sizeof probe, 100) ==
                static_cast<long>(sizeof probe));

    device = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
}

ASTIA_TEST(ext4_vfs_async_mount_reads_superblock) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);

    auto mounted = astia::fs::mount_type_async("ext4", "/tmp/ext4", "/dev/fake-ext4");

    for (u32 i = 0; i < 100000 && !mounted.done(); ++i) {
        mounted.resume();
    }

    ASTIA_CHECK(mounted.done() && !mounted.failed() && mounted.value() != nullptr &&
                *mounted.value() == 0);

    auto known = astia::fs::open("/tmp/ext4/known.txt");

    ASTIA_CHECK(known);

    known = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
}

ASTIA_TEST(ext4_vfs_async_metadata_contracts) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto drive = [](auto& task) {
        for (u32 i = 0; i < 100000 && !task.done(); ++i) {
            task.resume();
        }
    };

    auto type = astia::fs::node_type("/tmp/ext4/known.txt");

    drive(type);

    ASTIA_CHECK(type.done() && !type.failed() && type.value() != nullptr &&
                *type.value() == astia::fs::directory_reg);

    auto missing = astia::fs::node_type("/tmp/ext4/missing.txt");

    drive(missing);

    ASTIA_CHECK(missing.done() && !missing.failed() && missing.value() != nullptr &&
                *missing.value() == astia::fs::directory_unknown);

    astia::fs::node_metadata info{};

    auto info_task = astia::fs::node_info("/tmp/ext4/known.txt", info);

    drive(info_task);

    ASTIA_CHECK(info_task.done() && !info_task.failed() && info_task.value() != nullptr &&
                *info_task.value() == 0);
    ASTIA_CHECK(info.type == astia::fs::directory_reg && info.inode == 12);
    ASTIA_CHECK(info.mode.permissions().raw() == 0644);

    char short_target[64]{};

    auto link =
        astia::fs::read_symlink("/tmp/ext4/known", short_target, sizeof short_target);

    drive(link);

    ASTIA_CHECK(link.done() && !link.failed() && link.value() != nullptr &&
                *link.value() == 9);
    ASTIA_CHECK(std::strcmp(short_target, "known.txt") == 0);

    char long_target[80]{};

    auto long_link =
        astia::fs::read_symlink("/tmp/ext4/long", long_target, sizeof long_target);

    drive(long_link);

    ASTIA_CHECK(long_link.done() && !long_link.failed() && long_link.value() != nullptr &&
                *long_link.value() == 64);

    for (u32 i = 0; i < 64; ++i) {
        ASTIA_CHECK(long_target[i] == static_cast<char>('a' + i % 26));
    }

    char tiny[8]{};

    auto too_small = astia::fs::read_symlink("/tmp/ext4/long", tiny, sizeof tiny);

    drive(too_small);

    ASTIA_CHECK(too_small.done() && !too_small.failed() && too_small.value() != nullptr &&
                *too_small.value() == -ENAMETOOLONG);

    char entry[32]{};

    astia::fs::file_type entry_type{};

    u64 entry_inode = 0;

    auto directory = astia::fs::read_directory("/tmp/ext4", 2, entry, sizeof entry,
                                               &entry_type, &entry_inode);

    drive(directory);

    ASTIA_CHECK(directory.done() && !directory.failed() && directory.value() != nullptr &&
                *directory.value() == 1);
    ASTIA_CHECK(std::strcmp(entry, "known.txt") == 0 &&
                entry_type == astia::fs::directory_reg && entry_inode == 12);

    auto directory_handle = astia::fs::open_directory("/tmp/ext4");

    ASTIA_CHECK(directory_handle);

    auto node_directory = astia::fs::read_directory(
        directory_handle, 2, entry, sizeof entry, &entry_type, &entry_inode);

    drive(node_directory);

    ASTIA_CHECK(node_directory.done() && !node_directory.failed() &&
                node_directory.value() != nullptr && *node_directory.value() == 1);
    ASTIA_CHECK(std::strcmp(entry, "known.txt") == 0 &&
                entry_type == astia::fs::directory_reg && entry_inode == 12);

    directory_handle = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
}

ASTIA_TEST(devfs_mount_point_reports_a_directory_mode) {
    initialize_runtime();

    const auto mode = astia::fs::node_mode("/dev");

    ASTIA_CHECK(astia::fs::node_type_sync("/dev") == astia::fs::directory_dir);
    ASTIA_CHECK(mode.is_directory());
    ASTIA_CHECK(mode.other_allows(astia::fs::permission_bits::execute));
}

ASTIA_TEST(devfs_unregister_and_reprobe_replaces_node) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto registered = astia::mm::shptr<astia::fs::file>::borrowed(&fake_file);
    auto old        = astia::fs::open("/dev/fake-ext4");

    ASTIA_CHECK(old);
    ASTIA_CHECK(astia::fs::unregister_device_node(fake_handle) == 0);

    fake_registered = false;

    ASTIA_CHECK(astia::fs::unregister_device_node(fake_handle) == -ENOENT);
    ASTIA_CHECK(!astia::fs::node_mode("/dev/fake-ext4").exists());

    astia::fs::device_node_descriptor descriptor{};

    descriptor.name        = "fake-ext4";
    descriptor.node        = registered;
    descriptor.type        = astia::fs::file_type::block;
    descriptor.permissions = astia::fs::file_permissions(0444);

    ASTIA_CHECK(astia::fs::register_device_node(descriptor, fake_handle) == 0);

    fake_registered = true;

    auto current = astia::fs::open("/dev/fake-ext4");

    ASTIA_CHECK(current);

    char data[512]{};

    ASTIA_CHECK(old && old->read(data, sizeof data) == 512);
    ASTIA_CHECK(current && current->read(data, sizeof data) == 512);
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
}

ASTIA_TEST(ext4_vfs_rejects_bad_images_and_mutations) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto known = astia::fs::open("/tmp/ext4/known.txt");

    ASTIA_CHECK(known && known->write("x", 1) == -EROFS);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/ext4/known.txt", false) == -EROFS);

    known = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);

    fake_device.corrupt_magic();
    ASTIA_CHECK(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") < 0);
    fake_device.make_valid_image();
    fake_device.enable_journal();
    ASTIA_CHECK(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0);
    ASTIA_CHECK(astia::fs::read_only_path("/tmp/ext4"));

    auto journaled = astia::fs::open("/tmp/ext4/known.txt");

    char journal_data[32]{};

    ASTIA_CHECK(journaled);
    ASTIA_CHECK(journaled && journaled->read(journal_data, sizeof journal_data) == 16);
    ASTIA_CHECK(std::strcmp(journal_data, "hello from ext4\n") == 0);
    ASTIA_CHECK(journaled && journaled->write("x", 1) == -EROFS);
    ASTIA_CHECK(journaled && journaled->truncate_sync(0) == -EROFS);

    journaled = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
    fake_device.make_valid_image();
}

ASTIA_TEST(ext4_vfs_reads_indexed_directory) {
    initialize_runtime();
    fake_device.make_indexed_image();
    mount_fixture(fake_device, fake_file);

    auto known = astia::fs::open("/tmp/ext4/known.txt");

    ASTIA_CHECK(known);

    char data[32]{};

    ASTIA_CHECK(known && known->read(data, sizeof data) == 16);
    ASTIA_CHECK(std::strcmp(data, "hello from ext4\n") == 0);

    char name[32]{};

    astia::fs::file_type type{};

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/ext4", 2, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "known.txt") == 0 && type == astia::fs::directory_reg);

    // The indexed walk has its own async path (HTree probe plus leaf scan).
    auto async_type = astia::fs::node_type("/tmp/ext4/known.txt");

    for (u32 i = 0; i < 100000 && !async_type.done(); ++i) {
        async_type.resume();
    }

    ASTIA_CHECK(async_type.done() && !async_type.failed() &&
                async_type.value() != nullptr &&
                *async_type.value() == astia::fs::directory_reg);

    char entry[32]{};

    astia::fs::file_type entry_type{};

    u64 entry_inode = 0;

    auto dots = astia::fs::read_directory("/tmp/ext4", 1, entry, sizeof entry,
                                          &entry_type, &entry_inode);

    for (u32 i = 0; i < 100000 && !dots.done(); ++i) {
        dots.resume();
    }

    ASTIA_CHECK(dots.done() && !dots.failed() && dots.value() != nullptr &&
                *dots.value() == 1);
    ASTIA_CHECK(std::strcmp(entry, "..") == 0 && entry_inode == 2);

    auto indexed_entry = astia::fs::read_directory("/tmp/ext4", 2, entry, sizeof entry,
                                                   &entry_type, &entry_inode);

    for (u32 i = 0; i < 100000 && !indexed_entry.done(); ++i) {
        indexed_entry.resume();
    }

    ASTIA_CHECK(indexed_entry.done() && !indexed_entry.failed() &&
                indexed_entry.value() != nullptr && *indexed_entry.value() == 1);
    ASTIA_CHECK(std::strcmp(entry, "known.txt") == 0 &&
                entry_type == astia::fs::directory_reg && entry_inode == 12);

    known = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/ext4") == 0);
    fake_device.make_valid_image();
}

namespace astia::fs {
    // The fixture is an unprivileged caller: device access follows the node's
    // permission bits so the read-only source stays read-only.
    bool caller_can_access(file_mode mode, uid_t, gid_t, permission_bits want) {
        return mode.other_allows(want);
    }
} // namespace astia::fs

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
}

namespace astia::module {
    bool make_resident() {
        return true;
    }
} // namespace astia::module
