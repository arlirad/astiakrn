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

#include "fat32.hpp"

#include <cstdlib>
#include <cstring>

alignas(16) unsigned char fat_test_heap_storage[256_kib];

#include <astia/dev/blk/blkdev.hpp>

#include "devfs.hpp"
#include "device_file.hpp"

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
}

namespace astia::fs {
    // The fixture is an unprivileged caller: device access follows the node's
    // permission bits.
    bool caller_can_access(file_mode mode, uid_t, gid_t, permission_bits want) {
        return mode.other_allows(want);
    }
} // namespace astia::fs

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
} // namespace astia::log::detail

namespace astia::module {
    bool make_resident() {
        return true;
    }
} // namespace astia::module

namespace {
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;

    constexpr u32 image_bps         = 512;
    constexpr u32 image_sectors     = 8192;
    constexpr u32 image_reserved    = 32;
    constexpr u32 image_fat_count   = 2;
    constexpr u32 image_fat_sectors = 64;
    constexpr u32 image_root        = 2;
    constexpr u32 image_data_start = image_reserved + image_fat_count * image_fat_sectors;

    class fake_blkdev final : public astia::dev::blk::blkdev {
        public:
        static constexpr u32 image_size = image_sectors * image_bps;

        fake_blkdev() : blkdev("fake-fat", image_size, image_bps) {
            make_image();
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

        u64 cluster_at(u32 cluster) const {
            return (static_cast<u64>(image_data_start) + (cluster - 2)) * image_bps;
        }

        void set_fat(u32 cluster, u32 value) {
            for (u32 copy = 0; copy < image_fat_count; ++copy) {
                put32((static_cast<u64>(image_reserved) + copy * image_fat_sectors) *
                              image_bps +
                          static_cast<u64>(cluster) * 4,
                      value);
            }
        }

        void short_entry(u64 offset, const char* name, u8 attributes, u32 cluster,
                         u32 size) {
            for (u32 i = 0; i < 11; ++i) {
                _image[offset + i] = name[i] == '\0' ? ' ' : static_cast<u8>(name[i]);
            }

            _image[offset + 0x0B] = attributes;

            put16(offset + 0x0E, 0x6000);
            put16(offset + 0x10, 0x5021);
            put16(offset + 0x12, 0x5021);
            put16(offset + 0x14, static_cast<u16>(cluster >> 16));
            put16(offset + 0x16, 0x6000);
            put16(offset + 0x18, 0x5021);
            put16(offset + 0x1A, static_cast<u16>(cluster));
            put32(offset + 0x1C, size);
        }

        void make_image() {
            std::memset(_image, 0, sizeof _image);

            _image[0] = 0xEB;
            _image[1] = 0x58;
            _image[2] = 0x90;

            std::memcpy(_image + 3, "MSWIN4.1", 8);
            put16(0x0B, image_bps);

            _image[0x0D] = 1;

            put16(0x0E, image_reserved);

            _image[0x10] = image_fat_count;
            _image[0x15] = 0xF8;

            put32(0x20, image_sectors);
            put32(0x24, image_fat_sectors);
            put32(0x2C, image_root);
            put16(0x30, 1);
            put16(0x32, 6);

            _image[0x40] = 0x80;
            _image[0x42] = 0x29;

            put32(0x43, 0x12345678);
            std::memcpy(_image + 0x47, "ASTIA ESP  ", 11);
            std::memcpy(_image + 0x52, "FAT32   ", 8);
            put16(0x1FE, 0xAA55);

            std::memcpy(_image + 6 * image_bps, _image, image_bps);

            put32(image_bps + 0x000, 0x41615252);
            put32(image_bps + 0x1E4, 0x61417272);
            put32(image_bps + 0x1E8, image_sectors - image_data_start - 5);
            put32(image_bps + 0x1EC, 7);
            put32(image_bps + 0x1FC, 0xAA550000);

            set_fat(0, 0x0FFFFFF8);
            set_fat(1, 0x0FFFFFFF);
            set_fat(image_root, 0x0FFFFFFF);
            set_fat(3, 0x0FFFFFFF);
            set_fat(4, 0x0FFFFFFF);
            set_fat(5, 0x0FFFFFFF);
            set_fat(6, 0x0FFFFFFF);

            const u64 root = cluster_at(image_root);

            short_entry(root + 0 * 32, "HELLO   TXT", 0x20, 3, 5);
            short_entry(root + 3 * 32, "LONGFI~1TXT", 0x20, 4, 9);
            short_entry(root + 4 * 32, "SUB        ", 0x10, 5, 0);
            short_entry(root + 5 * 32, "ASTIA ESP  ", 0x08, 0, 0);

            // Long name records for LONGFI~1.TXT: "Long file name.txt".
            const char* long_name = "Long file name.txt";

            const u32 units     = 18;
            const u32 lfn_count = (units + 12) / 13;
            u8        sum       = 0;

            for (u32 i = 0; i < 11; ++i) {
                sum = static_cast<u8>(((sum & 1) << 7) + (sum >> 1) +
                                      static_cast<u8>("LONGFI~1TXT"[i]));
            }

            static constexpr u32 offsets[13] = {1,  3,  5,  7,  9,  14, 16,
                                                18, 20, 22, 24, 28, 30};

            for (u32 slot = 0; slot < lfn_count; ++slot) {
                const u32 sequence = lfn_count - slot;
                const u64 offset   = root + 3 * 32 - static_cast<u64>(sequence) * 32;
                const u32 base     = (sequence - 1) * 13;

                _image[offset]      = static_cast<u8>(sequence | (slot == 0 ? 0x40 : 0));
                _image[offset + 11] = 0x0F;
                _image[offset + 13] = sum;

                for (u32 i = 0; i < 13; ++i) {
                    const u32 index = base + i;
                    u16       unit  = 0xFFFF;

                    if (index < units)
                        unit = static_cast<u16>(static_cast<u8>(long_name[index]));
                    else if (index == units)
                        unit = 0;

                    put16(offset + offsets[i], unit);
                }
            }

            std::memcpy(_image + cluster_at(3), "hello", 5);
            std::memcpy(_image + cluster_at(4), "long text", 9);

            const u64 sub = cluster_at(5);

            short_entry(sub + 0 * 32, ".          ", 0x10, 5, 0);
            short_entry(sub + 1 * 32, "..         ", 0x10, 0, 0);
            short_entry(sub + 2 * 32, "INNER   TXT", 0x20, 6, 4);
            std::memcpy(_image + cluster_at(6), "deep", 4);
        }

        void corrupt_primary() {
            _image[0x1FE] = 0;
        }

        void corrupt_backup() {
            _image[6 * image_bps + 0x1FE] = 0;
        }

        void restore_boot() {
            _image[0x1FE]                 = 0x55;
            _image[0x1FF]                 = 0xAA;
            _image[6 * image_bps + 0x1FE] = 0x55;
            _image[6 * image_bps + 0x1FF] = 0xAA;
        }

        void format_fat32() {
            make_image();
        }

        /// A small FAT16 volume: fixed root area after the FATs, 16-bit FAT
        /// entries, no FSInfo and no root cluster.
        void format_fat16() {
            std::memset(_image, 0, sizeof _image);

            constexpr u32 reserved     = 1;
            constexpr u32 fats         = 2;
            constexpr u32 fat_sectors  = 32;
            constexpr u32 root_entries = 512;
            constexpr u32 root_sectors = root_entries * 32 / image_bps;
            constexpr u32 data_start   = reserved + fats * fat_sectors + root_sectors;

            _image[0] = 0xEB;
            _image[1] = 0x3C;
            _image[2] = 0x90;

            std::memcpy(_image + 3, "MSDOS5.0", 8);
            put16(0x0B, image_bps);

            _image[0x0D] = 1;

            put16(0x0E, reserved);

            _image[0x10] = fats;

            put16(0x11, root_entries);
            put16(0x13, image_sectors);

            _image[0x15] = 0xF8;

            put16(0x16, fat_sectors);
            put16(0x18, 32);
            put16(0x1A, 64);

            _image[0x26] = 0x29;

            put32(0x27, 0x12345678);
            std::memcpy(_image + 0x2B, "NO NAME    ", 11);
            std::memcpy(_image + 0x36, "FAT16   ", 8);
            put16(0x1FE, 0xAA55);

            for (u32 copy = 0; copy < fats; ++copy) {
                const u64 base =
                    static_cast<u64>(reserved + copy * fat_sectors) * image_bps;

                put16(base + 0, 0xFFF8);
                put16(base + 2, 0xFFFF);
                put16(base + 4, 0xFFFF);
            }

            const u64 root = static_cast<u64>(reserved + fats * fat_sectors) * image_bps;

            short_entry(root, "HELLO   TXT", 0x20, 2, 5);

            std::memcpy(_image + static_cast<u64>(data_start) * image_bps, "hello", 5);
        }

        /// Write the current image somewhere for fsck.fat, when requested.
        bool dump(const char* path) {
            if (path == nullptr)
                return true;

            std::FILE* out = std::fopen(path, "wb");
            if (out == nullptr)
                return false;

            const bool ok = std::fwrite(_image, 1, sizeof _image, out) == sizeof _image;

            std::fclose(out);

            return ok;
        }

        long ioctl(astia::u64 request, void* argp, astia::usz size) override {
            if (request == astia::dev::blk::ioctl_blk_max_transfer) {
                if (argp == nullptr || size != sizeof(astia::u32))
                    return -EINVAL;

                *static_cast<astia::u32*>(argp) = 64 * 1024;

                return 0;
            }

            return -ENOTTY;
        }

        protected:
        long read_blocks(void* buffer, u32 length, u64 offset) override {
            std::memcpy(buffer, _image + offset, length);

            return static_cast<long>(length);
        }

        long write_blocks(const void* buffer, u32 length, u64 offset) override {
            std::memcpy(_image + offset, buffer, length);

            return static_cast<long>(length);
        }

        private:
        u8 _image[image_size]{};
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
        astia::mm::heap::configure(fat_test_heap_storage, sizeof fat_test_heap_storage,
                                   no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());
        ASTIA_CHECK(astia::fs::init());

        devfs_type.attach(&devfs_mount);
        ASTIA_CHECK(astia::fs::register_type(&devfs_type) == 0);
        ASTIA_CHECK(astia::fs::mount_type("devfs", "/dev") == 0);
        ASTIA_CHECK(astia::fs::activate_device_namespace() == 0);
        ASTIA_CHECK(astia::fat::register_filesystem());

        initialized = true;
    }

    void mount_fixture(fake_blkdev& device, astia::dev::device_file& file) {
        (void) device;

        if (!fake_registered) {
            astia::fs::device_node_descriptor descriptor{};

            descriptor.name        = "fake-fat";
            descriptor.node        = astia::mm::shptr<astia::fs::file>::borrowed(&file);
            descriptor.type        = astia::fs::file_type::block;
            descriptor.permissions = astia::fs::file_permissions(0666);

            ASTIA_CHECK(astia::fs::register_device_node(descriptor, fake_handle) == 0);

            fake_registered = true;
        }

        if (!fake_mountpoint) {
            ASTIA_CHECK(astia::fs::make_directory_sync(
                            "/tmp/fat", astia::fs::creation_attributes{
                                            astia::fs::file_permissions(0755),
                                            astia::uid_t{}, astia::gid_t{}}) == 0);

            fake_mountpoint = true;
        }

        ASTIA_CHECK(astia::fs::mount_type("fat", "/tmp/fat", "/dev/fake-fat") == 0);
    }

    astia::fs::creation_attributes directory_attributes() {
        return astia::fs::creation_attributes{astia::fs::file_permissions(0755),
                                              astia::uid_t{}, astia::gid_t{}};
    }
} // namespace

ASTIA_TEST(fat_vfs_mount_read_stat_readdir_and_lifetime) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto hello = astia::fs::open("/tmp/fat/HELLO.TXT");

    ASTIA_CHECK(hello);

    char data[32]{};

    ASTIA_CHECK(hello && hello->read(data, sizeof data) == 5);
    ASTIA_CHECK(std::strcmp(data, "hello") == 0);

    auto long_file = astia::fs::open("/tmp/fat/Long file name.txt");

    ASTIA_CHECK(long_file);

    std::memset(data, 0, sizeof data);
    ASTIA_CHECK(long_file && long_file->read(data, sizeof data) == 9);
    ASTIA_CHECK(std::strcmp(data, "long text") == 0);

    auto inner = astia::fs::open("/tmp/fat/SUB/INNER.TXT");

    ASTIA_CHECK(inner);

    std::memset(data, 0, sizeof data);
    ASTIA_CHECK(inner && inner->read(data, sizeof data) == 4);
    ASTIA_CHECK(std::strcmp(data, "deep") == 0);

    char canonical[astia::fs::path_max]{};

    ASTIA_CHECK(astia::fs::resolve_path_sync("/tmp/fat/./HELLO.TXT", canonical,
                                             sizeof canonical) == 0);
    ASTIA_CHECK(std::strcmp(canonical, "/tmp/fat/HELLO.TXT") == 0);
    ASTIA_CHECK(astia::fs::node_type_sync("/tmp/fat/SUB") == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::node_mode("/tmp/fat").permissions().raw() == 0755);
    ASTIA_CHECK(astia::raw_id(astia::fs::node_uid("/tmp/fat/HELLO.TXT")) == 0);

    char name[64]{};

    astia::fs::file_type type{};

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, ".") == 0 && type == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 1, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "..") == 0 && type == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 2, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "HELLO.TXT") == 0 && type == astia::fs::directory_reg);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 3, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "Long file name.txt") == 0);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 4, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "SUB") == 0 && type == astia::fs::directory_dir);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 5, name, sizeof name, &type,
                                               nullptr) == 0);

    ASTIA_CHECK(!astia::fs::open("/tmp/fat/missing.txt"));
    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == -EBUSY);

    hello     = {};
    long_file = {};
    inner     = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);
}

ASTIA_TEST(fat_vfs_async_mount_reads_boot_sector) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);

    auto mounted = astia::fs::mount_type_async("fat", "/tmp/fat", "/dev/fake-fat");

    for (u32 i = 0; i < 100000 && !mounted.done(); ++i) {
        mounted.resume();
    }

    ASTIA_CHECK(mounted.done() && !mounted.failed() && mounted.value() != nullptr &&
                *mounted.value() == 0);

    auto hello = astia::fs::open("/tmp/fat/HELLO.TXT");

    ASTIA_CHECK(hello);

    hello = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);
}

ASTIA_TEST(fat_vfs_create_write_rename_and_remove) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto created = astia::fs::open("/tmp/fat/NEW.TXT",
                                   ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(created);

    const char* text = "created through the VFS";

    ASTIA_CHECK(created && created->write(text, 22) == 22);

    char data[32]{};

    ASTIA_CHECK(created && created->seek(0, 0) == 0);
    ASTIA_CHECK(created && created->read(data, sizeof data) == 22);
    ASTIA_CHECK(std::memcmp(data, text, 22) == 0);

    created = {};

    ASTIA_CHECK(astia::fs::rename_path_sync("/tmp/fat/NEW.TXT", "/tmp/fat/REN.TXT") == 0);
    ASTIA_CHECK(!astia::fs::open("/tmp/fat/NEW.TXT"));

    auto reopened = astia::fs::open("/tmp/fat/REN.TXT");

    ASTIA_CHECK(reopened);

    std::memset(data, 0, sizeof data);
    ASTIA_CHECK(reopened && reopened->read(data, sizeof data) == 22);
    ASTIA_CHECK(std::memcmp(data, text, 22) == 0);

    reopened = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/REN.TXT", false) == 0);
    ASTIA_CHECK(!astia::fs::open("/tmp/fat/REN.TXT"));

    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/fat/NEWDIR", directory_attributes()) == 0);

    auto nested = astia::fs::open("/tmp/fat/NEWDIR/NESTED.BIN",
                                  ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(nested);
    ASTIA_CHECK(nested && nested->write("xyz", 3) == 3);

    nested = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/NEWDIR", true) == -ENOTEMPTY);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/NEWDIR/NESTED.BIN", false) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/NEWDIR", true) == 0);

    // Exercise a multi-cluster contiguous run through the VFS write/read path.
    constexpr u32 big_size = 128 * 1024;
    u8            big[big_size];

    for (u32 i = 0; i < big_size; ++i) {
        big[i] = static_cast<u8>((i * 31u + 7u) & 0xFFu);
    }

    auto big_file = astia::fs::open("/tmp/fat/BIG.BIN",
                                    ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(big_file);
    ASTIA_CHECK(big_file && big_file->write(big, big_size) == big_size);
    ASTIA_CHECK(big_file && big_file->seek(0, 0) == 0);

    std::memset(big, 0, sizeof big);

    ASTIA_CHECK(big_file && big_file->read(big, big_size) == big_size);

    for (u32 i = 0; i < big_size; ++i) {
        ASTIA_CHECK(big[i] == static_cast<u8>((i * 31u + 7u) & 0xFFu));
    }

    big_file = {};

    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/BIG.BIN", false) == 0);

    const char* dump_path = std::getenv("FAT_TEST_IMAGE");
    if (dump_path != nullptr)
        ASTIA_CHECK(fake_device.dump(dump_path));

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);
}

ASTIA_TEST(fat_vfs_recovers_from_backup_boot_sector) {
    initialize_runtime();

    fake_device.corrupt_primary();

    mount_fixture(fake_device, fake_file);

    auto hello = astia::fs::open("/tmp/fat/HELLO.TXT");

    ASTIA_CHECK(hello);

    char data[8]{};

    ASTIA_CHECK(hello && hello->read(data, sizeof data) == 5);
    ASTIA_CHECK(std::strcmp(data, "hello") == 0);

    hello = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);

    fake_device.restore_boot();
}

ASTIA_TEST(fat_vfs_sets_timestamps) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    astia::fs::file_timestamps when{};

    when.atime_sec = 1700000000;
    when.mtime_sec = 1600000000;
    when.ctime_sec = 1500000000;

    ASTIA_CHECK(astia::fs::touch_path_sync("/tmp/fat/HELLO.TXT", when, true) == 0);

    const auto read = astia::fs::node_timestamps("/tmp/fat/HELLO.TXT");

    // FAT stores the write time with 2-second granularity and the access
    // time as a date only.
    ASTIA_CHECK(read.mtime_sec == 1600000000);
    ASTIA_CHECK(read.ctime_sec == 1500000000);
    ASTIA_CHECK(read.atime_sec != 0);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);
}

ASTIA_TEST(fat_vfs_defers_unlink_of_open_files) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    auto created = astia::fs::open("/tmp/fat/DEFER.TXT",
                                   ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(created);

    const char* text = "deferred data";

    ASTIA_CHECK(created && created->write(text, 13) == 13);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/DEFER.TXT", false) == 0);

    char data[32]{};

    ASTIA_CHECK(created && created->seek(0, 0) == 0);
    ASTIA_CHECK(created && created->read(data, sizeof data) == 13);
    ASTIA_CHECK(std::memcmp(data, text, 13) == 0);
    ASTIA_CHECK(!astia::fs::open("/tmp/fat/DEFER.TXT"));

    created = {};

    // The next mutating mount operation reclaims the orphaned chain.
    ASTIA_CHECK(
        astia::fs::make_directory_sync("/tmp/fat/RECLAIM", directory_attributes()) == 0);
    ASTIA_CHECK(astia::fs::remove_path_sync("/tmp/fat/RECLAIM", true) == 0);

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);
}

ASTIA_TEST(fat_vfs_mounts_a_fat16_esp) {
    initialize_runtime();

    fake_device.format_fat16();

    mount_fixture(fake_device, fake_file);

    auto hello = astia::fs::open("/tmp/fat/HELLO.TXT");

    ASTIA_CHECK(hello);

    char data[8]{};

    ASTIA_CHECK(hello && hello->read(data, sizeof data) == 5);
    ASTIA_CHECK(std::strcmp(data, "hello") == 0);

    hello = {};

    char name[32]{};

    astia::fs::file_type type{};

    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 0, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, ".") == 0);
    ASTIA_CHECK(astia::fs::read_directory_sync("/tmp/fat", 2, name, sizeof name, &type,
                                               nullptr) == 1);
    ASTIA_CHECK(std::strcmp(name, "HELLO.TXT") == 0);

    // The fixed root area still accepts new entries while it has room.
    auto created = astia::fs::open("/tmp/fat/SMALL.TXT",
                                   ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(created);
    ASTIA_CHECK(created && created->write("tiny", 4) == 4);

    created = {};

    const char* dump_path = std::getenv("FAT_TEST_IMAGE16");

    if (dump_path != nullptr)
        ASTIA_CHECK(fake_device.dump(dump_path));

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);

    fake_device.format_fat32();
}

ASTIA_TEST(fat_vfs_rejects_a_broken_boot_sector) {
    initialize_runtime();

    fake_device.corrupt_primary();
    fake_device.corrupt_backup();

    ASTIA_CHECK(astia::fs::mount_type("fat", "/tmp/fat", "/dev/fake-fat") < 0);

    fake_device.restore_boot();
}

ASTIA_TEST(fat_vfs_large_file_roundtrip_and_fsck) {
    initialize_runtime();
    mount_fixture(fake_device, fake_file);

    constexpr u32 big_size = 128 * 1024;
    u8            big[big_size];

    for (u32 i = 0; i < big_size; ++i) {
        big[i] = static_cast<u8>((i * 17u + 3u) & 0xFFu);
    }

    auto big_file = astia::fs::open("/tmp/fat/BIG2.BIN",
                                    ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT, nullptr);

    ASTIA_CHECK(big_file);
    ASTIA_CHECK(big_file && big_file->write(big, big_size) == big_size);
    ASTIA_CHECK(big_file && big_file->seek(0, 0) == 0);

    std::memset(big, 0, sizeof big);

    ASTIA_CHECK(big_file && big_file->read(big, big_size) == big_size);

    for (u32 i = 0; i < big_size; ++i) {
        ASTIA_CHECK(big[i] == static_cast<u8>((i * 17u + 3u) & 0xFFu));
    }

    big_file = {};

    ASTIA_CHECK(astia::fs::unmount_type("/tmp/fat") == 0);

    const char* dump_path = std::getenv("FAT_TEST_IMAGE");
    if (dump_path != nullptr)
        ASTIA_CHECK(fake_device.dump(dump_path));
}
