#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
using astia::operator""_mib;
using astia::operator""_kib;

#include "arena.hpp"
#include "devfs.hpp"
#include "di_context.hpp"
#include "ext4.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

alignas(16) unsigned char ext4_rw_heap_storage[1_mib];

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

    astia::fs::creation_attributes symlink_attributes() {
        return astia::fs::creation_attributes{astia::fs::default_symlink_permissions,
                                              astia::uid_t{}, astia::gid_t{}};
    }

    using astia::i32;
    using astia::i64;
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;

    constexpr u32 sector_size                = 512;
    constexpr u32 payload_size               = 100000;
    constexpr u32 legacy_payload_size        = 200_kib;
    constexpr u32 legacy_unlink_payload_size = 700;
    constexpr u32 legacy_rw_payload_size     = 200_kib;
    constexpr u32 ext3_payload_size          = 400_kib;
    constexpr u32 ext3_truncated_size        = 100_kib;
    constexpr u32 ext3_initial_write         = 300_kib;
    constexpr u32 inline_grown_size          = 300;
    constexpr u32 inline_tiny_size           = 10;
    constexpr u32 inline_block_size          = 200;
    constexpr u32 inline_append_size         = 50;
    constexpr u32 bigalloc_initial_size      = 200_kib;
    constexpr u32 bigalloc_appended_size     = 250_kib;
    constexpr u32 bigalloc_truncated_size    = 100_kib;
    constexpr u32 verity_pattern_size        = 4096;
    constexpr u32 bigalloc_uninit_file_size  = 64_mib;
    constexpr u32 bigalloc_uninit_chunk_size = 256_kib;
    constexpr u32 verity_inode_flag          = 0x00100000;

    u8 payload[payload_size];
    u8 readback[payload_size];
    u8 legacy_buffer[legacy_payload_size];
    u8 legacy_rw_buffer[legacy_rw_payload_size];
    u8 ext3_buffer[ext3_payload_size];
    u8 ext3_readback[ext3_payload_size];
    u8 inline_rw_buffer[512];
    u8 verity_buffer[verity_pattern_size];
    u8 bigalloc_uninit_buffer[bigalloc_uninit_chunk_size];

    u32 parking_events = 0;

    u8 pattern_byte(u32 index) {
        return static_cast<u8>((index * 37u + 11u) & 0xFFu);
    }

    bool check(bool condition, const char* description) {
        if (!condition)
            std::printf("FAIL: %s\n", description);

        return condition;
    }

    u64 ext4_round_trip_seconds(u64 seconds) {
        const i64 base  = static_cast<i64>(static_cast<i32>(static_cast<u32>(seconds)));
        const u64 epoch = (static_cast<u64>(static_cast<i64>(seconds) - base) >> 32) & 3u;

        return static_cast<u64>(base) + (epoch << 32);
    }

    template <typename T>
    bool check_handle(const astia::mm::shptr<T>& handle, const char* description) {
        return check(handle.get() != nullptr, description);
    }

    class fake_blkdev final : public astia::dev::blk::blkdev {
        public:
        fake_blkdev() : blkdev("fake-ext4", 0, sector_size) {}

        long ioctl(u64 request, void* argp, usz size) override {
            if (request == astia::dev::blk::ioctl_blk_max_transfer) {
                if (argp == nullptr || size != sizeof(u32))
                    return -EINVAL;

                *static_cast<u32*>(argp) = 64 * 1024;

                return 0;
            }

            return -ENOTTY;
        }

        ~fake_blkdev() {
            std::free(image);
        }

        bool load(const char* path) {
            std::FILE* file = std::fopen(path, "rb");
            if (file == nullptr)
                return false;

            if (std::fseek(file, 0, SEEK_END) != 0) {
                std::fclose(file);

                return false;
            }

            const long end = std::ftell(file);

            if (end <= 0 || std::fseek(file, 0, SEEK_SET) != 0) {
                std::fclose(file);

                return false;
            }

            const usz size = static_cast<usz>(end);

            u8* loaded = static_cast<u8*>(std::realloc(image, size));

            if (loaded == nullptr) {
                std::fclose(file);

                return false;
            }

            image = loaded;

            if (std::fread(image, 1, size, file) != size) {
                std::fclose(file);

                return false;
            }

            std::fclose(file);

            _size = size;

            configure_geometry(size, sector_size);

            return true;
        }

        bool store(const char* path) const {
            std::FILE* file = std::fopen(path, "wb");
            if (file == nullptr)
                return false;

            const bool written =
                std::fwrite(image, 1, static_cast<usz>(_size), file) == _size;

            return std::fclose(file) == 0 && written;
        }

        u64 size() const {
            return _size;
        }

        void set_parking(bool value) {
            _parking = value;
        }

        long submit(astia::io::request& request) override {
            if (!_parking)
                return astia::dev::blk::blkdev::submit(request);

            if (request.device().owner == nullptr) {
                ++parking_events;

                request.device().owner = this;

                request.park_device();

                return 0;
            }

            ++parking_events;

            const long result =
                request.direction() == astia::io::direction::input
                    ? read_blocks(request.buffer(), request.length(), request.offset())
                    : write_blocks(request.buffer(), request.length(), request.offset());

            if (result == 0)
                request.complete(true);

            return result;
        }

        protected:
        long read_blocks(void* buffer, u32 length, u64 offset) override {
            if (offset > _size || length > _size - offset)
                return -1;

            std::memcpy(buffer, image + offset, length);

            return length;
        }

        long write_blocks(const void* buffer, u32 length, u64 offset) override {
            if (offset > _size || length > _size - offset)
                return -1;

            std::memcpy(image + offset, buffer, length);

            return length;
        }

        private:
        u8*  image    = nullptr;
        u64  _size    = 0;
        bool _parking = false;
    };

    fake_blkdev                         fake_device;
    astia::dev::device_file             fake_file(&fake_device);
    astia::fs::filesystems::devfs       devfs_type;
    astia::fs::filesystems::devfs_mount devfs_mount;
    astia::fs::device_node_handle       fake_handle{};

    astia::core::task<astia::i64> image_read(void*, void* buffer, u32 length, u64 offset,
                                             astia::core::cltoken) {
        const long result = fake_device.read(buffer, length, offset);

        co_return result == static_cast<long>(length) ? static_cast<astia::i64>(length)
                                                      : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> image_write(void*, const void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        const long result = fake_device.write(buffer, length, offset);

        co_return result == static_cast<long>(length) ? static_cast<astia::i64>(length)
                                                      : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> image_read_batch(void*,
                                                   const astia::ext4::io_scatter* entries,
                                                   u32 count, astia::core::cltoken) {
        astia::i64 total = 0;

        for (u32 i = 0; i < count; ++i) {
            const long result =
                fake_device.read(entries[i].buffer, entries[i].length, entries[i].offset);

            if (result != static_cast<long>(entries[i].length))
                co_return static_cast<astia::i64>(-EIO);

            total += result;
        }

        co_return total;
    }

    astia::core::task<astia::i64>
    image_write_batch(void*, const astia::ext4::io_scatter* entries, u32 count,
                      astia::core::cltoken) {
        astia::i64 total = 0;

        for (u32 i = 0; i < count; ++i) {
            const long result = fake_device.write(entries[i].buffer, entries[i].length,
                                                  entries[i].offset);

            if (result != static_cast<long>(entries[i].length))
                co_return static_cast<astia::i64>(-EIO);

            total += result;
        }

        co_return total;
    }

    bool open_volume(astia::ext4::volume& v, bool writable) {
        astia::ext4::device_io io{image_read,       image_write,        nullptr,
                                  nullptr,          fake_device.size(), sector_size,
                                  image_read_batch, image_write_batch};

        return v.open(io, writable);
    }

    bool set_verity_flag(astia::ext4::volume& v, u32 inode_number) {
        astia::ext4::inode_record node;

        if (!v.read_inode(inode_number, node))
            return false;

        node.set_flags(node.flags() | verity_inode_flag);

        return v.write_inode(node);
    }

    bool write_pattern_chunk(astia::fs::open_file& target, u64 offset, u32 length) {
        for (u32 i = 0; i < length; ++i) {
            bigalloc_uninit_buffer[i] = pattern_byte(static_cast<u32>(offset + i));
        }

        return target.write(bigalloc_uninit_buffer, length, offset) ==
               static_cast<long>(length);
    }

    bool verify_pattern_chunk(astia::fs::open_file& target, u64 offset, u32 length) {
        if (target.read(bigalloc_uninit_buffer, length, offset) !=
            static_cast<long>(length))
            return false;

        for (u32 i = 0; i < length; ++i) {
            if (bigalloc_uninit_buffer[i] != pattern_byte(static_cast<u32>(offset + i)))
                return false;
        }

        return true;
    }

    bool make_orphan_list(astia::ext4::volume& v, u32 inode_number, u32 next_number) {
        if (next_number != 0) {
            astia::ext4::inode_record following;

            if (!v.read_inode(next_number, following))
                return false;

            following.set_dtime(0);
            following.set_links_count(0);

            if (!v.write_inode(following))
                return false;
        }

        astia::ext4::inode_record node;

        if (!v.read_inode(inode_number, node))
            return false;

        node.set_dtime(next_number);
        node.set_links_count(0);

        if (!v.write_inode(node))
            return false;

        v.sb().set_last_orphan(inode_number);

        return v.write_superblock();
    }

    bool make_orphan_file(astia::ext4::volume& v, u32 inode_number) {
        const u32 file_inode = v.sb().orphan_file_inum();
        if (file_inode == 0)
            return false;

        astia::ext4::inode_record file;

        if (!v.read_inode(file_inode, file))
            return false;

        u64 physical = 0;

        if (!astia::ext4::extent::map(v, file, 0, physical))
            return false;

        const u32 block_size = v.block_size();
        u8        block[astia::ext4::sector_size_max];

        if (!v.read_block(physical, block))
            return false;

        astia::ext4::store32(block, inode_number);
        astia::ext4::store32(block + block_size - 8, astia::ext4::orphan_file_magic);
        astia::ext4::store32(block + block_size - 4, 0);
        astia::ext4::store32(block + block_size - 4,
                             astia::ext4::orphan_block_checksum(
                                 v.checksum_seed(), file_inode, file.generation(),
                                 physical, block, block_size));

        if (!v.write_block(physical, block))
            return false;

        astia::ext4::inode_record victim;

        if (!v.read_inode(inode_number, victim))
            return false;

        victim.set_dtime(0);
        victim.set_links_count(0);

        if (!v.write_inode(victim))
            return false;

        v.sb().set_feature_ro_compat(v.sb().feature_ro_compat() |
                                     astia::ext4::ro_orphan_present);

        return v.write_superblock();
    }

    bool corrupt_orphan_file(astia::ext4::volume& v) {
        const u32 file_inode = v.sb().orphan_file_inum();
        if (file_inode == 0)
            return false;

        astia::ext4::inode_record file;

        if (!v.read_inode(file_inode, file))
            return false;

        u64 physical = 0;

        if (!astia::ext4::extent::map(v, file, 0, physical))
            return false;

        const u32 block_size = v.block_size();
        u8        block[astia::ext4::sector_size_max];

        if (!v.read_block(physical, block))
            return false;

        block[block_size - 4] ^= 0xFF;

        return v.write_block(physical, block);
    }

    bool no_mapping(u64, u64) {
        return true;
    }

    bool fixed_clock(u64& sec, u64& nsec) {
        sec  = 1700000000;
        nsec = 0;

        return true;
    }

    bool write_mmp_block(astia::ext4::volume& volume, u32 sequence, u64 seconds) {
        const u32 block_size = volume.block_size();
        u8        block[astia::ext4::sector_size_max]{};

        astia::ext4::mmp_encode(block, block_size, sequence, seconds,
                                astia::ext4::mmp_default_interval, "foreign", "other",
                                volume.checksum_seed(), volume.metadata_csum());

        return volume.write_home_block(volume.mmp_block(), block);
    }

    bool dump_mmp_block(astia::ext4::volume& volume) {
        const u32 block_size = volume.block_size();
        u8        block[astia::ext4::sector_size_max]{};

        if (!volume.read_home_block(volume.mmp_block(), block))
            return false;

        std::printf("MMP_BLOCK %llu\n",
                    static_cast<unsigned long long>(volume.mmp_block()));
        std::printf("MMP_MAGIC 0x%08x\n", astia::ext4::load32(block));
        std::printf("MMP_SEQUENCE 0x%08x\n", astia::ext4::load32(block + 4));
        std::printf("MMP_TIME %llu\n",
                    static_cast<unsigned long long>(astia::ext4::load64(block + 8)));
        std::printf("MMP_INTERVAL %u\n", static_cast<unsigned>(astia::ext4::load16(
                                             block + astia::ext4::mmp_interval_offset)));
        std::printf("MMP_CHECKSUM %s\n",
                    astia::ext4::mmp_valid(block, block_size, volume.checksum_seed(),
                                           volume.metadata_csum())
                        ? "ok"
                        : "bad");

        return true;
    }

    bool initialize_runtime(bool writable = true) {
        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(ext4_rw_heap_storage, sizeof ext4_rw_heap_storage,
                                   no_mapping);
        astia::fs::set_realtime_source(fixed_clock);

        if (!check(astia::mm::heap::init(), "heap init") ||
            !check(astia::fs::init(), "fs init"))
            return false;

        devfs_type.attach(&devfs_mount);

        if (!check(astia::fs::register_type(&devfs_type) == 0, "register devfs") ||
            !check(astia::fs::mount_type("devfs", "/dev") == 0, "mount devfs") ||
            !check(astia::fs::activate_device_namespace() == 0,
                   "activate device namespace"))
            return false;

        astia::fs::device_node_descriptor descriptor{};

        descriptor.name        = "fake-ext4";
        descriptor.node        = astia::mm::shptr<astia::fs::file>::borrowed(&fake_file);
        descriptor.type        = astia::fs::file_type::block;
        descriptor.permissions = astia::fs::default_block_device_permissions;

        if (!check(astia::fs::register_device_node(descriptor, fake_handle) == 0,
                   "register fake device"))
            return false;

        if (!check(astia::fs::make_directory_sync("/tmp/ext4", directory_attributes()) ==
                       0,
                   "create mount point"))
            return false;

        if (!check(astia::ext4::register_filesystem(), "register ext4"))
            return false;

        if (!check(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0,
                   "mount ext4"))
            return false;

        return writable
                   ? check(!astia::fs::read_only_path("/tmp/ext4"), "mount is writable")
                   : check(astia::fs::read_only_path("/tmp/ext4"), "mount is read-only");
    }

    bool verify_payload_prefix(const u8* data, u32 length) {
        for (u32 i = 0; i < length; ++i) {
            if (data[i] != pattern_byte(i))
                return false;
        }

        return true;
    }

    bool verify_legacy_files(bool writable) {
        auto big = astia::fs::open("/tmp/ext4/big.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(big, "open legacy big.bin") ||
            !check(big.get() != nullptr &&
                       big->size() == static_cast<long>(legacy_payload_size),
                   "legacy big.bin size") ||
            !check(big.get() != nullptr &&
                       big->read(legacy_buffer, legacy_payload_size) ==
                           static_cast<long>(legacy_payload_size),
                   "read legacy big.bin") ||
            !check(verify_payload_prefix(legacy_buffer, legacy_payload_size),
                   "legacy big.bin matches pattern"))
            return false;

        big = {};

        const char* plain_text = "filetype-less ext2 payload\n";

        const u32 plain_length = static_cast<u32>(std::strlen(plain_text));

        auto plain = astia::fs::open("/tmp/ext4/plain.txt", ASTIA_AIO_O_RDONLY);

        char plain_read[64]{};

        if (!check_handle(plain, "open legacy plain.txt") ||
            !check(plain.get() != nullptr && plain->read(plain_read, sizeof plain_read) ==
                                                 static_cast<long>(plain_length),
                   "read legacy plain.txt") ||
            !check(std::strcmp(plain_read, plain_text) == 0, "legacy plain.txt content"))
            return false;

        plain = {};

        if (!writable &&
            (!check(astia::fs::remove_path_sync("/tmp/ext4/big.bin", false) == -EROFS,
                    "legacy unlink is read-only") ||
             !check(astia::fs::make_directory_sync("/tmp/ext4/newdir",
                                                   directory_attributes()) == -EROFS,
                    "legacy mkdir is read-only")))
            return false;

        return true;
    }

    bool write_pattern(astia::fs::open_file& target, u8* buffer, u32 length, u32 offset) {
        for (u32 i = 0; i < length; ++i) {
            buffer[offset + i] = pattern_byte(offset + i);
        }

        return target.write(buffer + offset, length) == static_cast<long>(length);
    }

    bool write_text_file(const char* path, const char* text) {
        const u32 length = static_cast<u32>(std::strlen(text));

        auto handle = astia::fs::open(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_TRUNC |
                                                ASTIA_AIO_O_WRONLY);

        return check_handle(handle, "create text file") && handle.get() != nullptr &&
               handle->write(text, length) == static_cast<long>(length);
    }

    bool read_text_file(const char* path, const char* expected, const char* description) {
        const u32 length = static_cast<u32>(std::strlen(expected));

        auto handle = astia::fs::open(path, ASTIA_AIO_O_RDONLY);

        char text[128]{};

        return check_handle(handle, description) && handle.get() != nullptr &&
               handle->read(text, sizeof text) == static_cast<long>(length) &&
               check(std::strcmp(text, expected) == 0, description);
    }
} // namespace

int main(int argc, char** argv) {
    astia_test::install_di_context();

    const char* input  = argc > 1 ? argv[1] : std::getenv("EXT4_RW_IMAGE");
    const char* output = argc > 2 ? argv[2] : std::getenv("EXT4_RW_OUTPUT");
    const char* mode   = argc > 3 ? argv[3] : std::getenv("EXT4_RW_MODE");

    if (input == nullptr || output == nullptr) {
        std::printf("usage: %s INPUT OUTPUT [MODE]\n", argv[0]);

        return 2;
    }

    if (mode == nullptr)
        mode = "normal";

    if (!check(fake_device.load(input), "load input image"))
        return 1;

    const char* parking_env = std::getenv("EXT4_RW_PARKING");

    const bool parking = parking_env != nullptr && parking_env[0] != '\0' &&
                         std::strcmp(parking_env, "0") != 0;

    fake_device.set_parking(parking);

    if (std::strcmp(mode, "orphan-make-list") == 0 ||
        std::strcmp(mode, "orphan-make-chain") == 0 ||
        std::strcmp(mode, "orphan-make-file") == 0) {
        const bool chain = std::strcmp(mode, "orphan-make-chain") == 0;

        if (argc < (chain ? 6 : 5)) {
            std::printf("usage: %s INPUT OUTPUT %s INODE%s\n", argv[0], mode,
                        chain ? " NEXT" : "");

            return 2;
        }

        const u32 inode_number = static_cast<u32>(std::strtoul(argv[4], nullptr, 10));
        const u32 next_number =
            chain ? static_cast<u32>(std::strtoul(argv[5], nullptr, 10)) : 0;

        astia::ext4::volume volume;

        if (!check(inode_number != 0 && open_volume(volume, true),
                   "open volume for orphan fixture"))
            return 1;

        bool built = false;

        if (chain)
            built =
                next_number != 0 && make_orphan_list(volume, inode_number, next_number);
        else if (std::strcmp(mode, "orphan-make-list") == 0)
            built = make_orphan_list(volume, inode_number, 0);
        else
            built = make_orphan_file(volume, inode_number);

        if (!check(built, "build orphan fixture") ||
            !check(fake_device.store(output), "store orphan fixture"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "orphan-corrupt-file") == 0) {
        astia::ext4::volume volume;

        if (!check(open_volume(volume, true), "open volume for orphan corruption") ||
            !check(corrupt_orphan_file(volume), "corrupt orphan file") ||
            !check(fake_device.store(output), "store corrupted orphan fixture"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "mmp-active") == 0 || std::strcmp(mode, "mmp-clean") == 0 ||
        std::strcmp(mode, "mmp-dump") == 0) {
        const bool dump   = std::strcmp(mode, "mmp-dump") == 0;
        const bool active = std::strcmp(mode, "mmp-active") == 0;

        astia::ext4::volume volume;

        if (!check(open_volume(volume, !dump), "open volume for mmp"))
            return 1;

        const bool done =
            dump ? dump_mmp_block(volume)
                 : (check(volume.has_mmp(), "mmp feature is present") &&
                    write_mmp_block(volume,
                                    active ? 0x12345678u : astia::ext4::mmp_seq_clean,
                                    active ? 0u : 1700000000u));

        if (!check(done, "mmp block operation"))
            return 1;

        if (!dump && !check(fake_device.store(output), "store mmp image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "orphan-mount") == 0) {
        if (!initialize_runtime())
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount orphan-cleaned ext4") ||
            !check(fake_device.store(output), "store orphan-cleaned image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "legacy-read") == 0 ||
        std::strcmp(mode, "legacy-rw-read") == 0) {
        const bool writable = std::strcmp(mode, "legacy-rw-read") == 0;

        if (!initialize_runtime(writable) || !verify_legacy_files(writable))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount legacy image") ||
            !check(fake_device.store(output), "store legacy image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "ext3-rw") == 0) {
        if (!initialize_runtime())
            return 1;

        auto big =
            astia::fs::open("/tmp/ext4/big.bin", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(big, "create big.bin") ||
            !check(big.get() != nullptr, "big.bin handle") ||
            !check(write_pattern(*big, ext3_buffer, ext3_initial_write, 0),
                   "write initial big.bin payload") ||
            !check(big->size() == static_cast<long>(ext3_initial_write),
                   "initial big.bin size") ||
            !check(write_pattern(*big, ext3_buffer,
                                 ext3_payload_size - ext3_initial_write,
                                 ext3_initial_write),
                   "append big.bin payload") ||
            !check(big->size() == static_cast<long>(ext3_payload_size),
                   "grown big.bin size"))
            return 1;

        big = {};

        auto grown = astia::fs::open("/tmp/ext4/big.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(grown, "reopen grown big.bin") ||
            !check(grown.get() != nullptr &&
                       grown->read(ext3_readback, ext3_payload_size) ==
                           static_cast<long>(ext3_payload_size),
                   "read grown big.bin") ||
            !check(verify_payload_prefix(ext3_readback, ext3_payload_size),
                   "grown big.bin matches pattern"))
            return 1;

        grown = {};

        auto truncated = astia::fs::open("/tmp/ext4/big.bin", ASTIA_AIO_O_RDWR);

        if (!check_handle(truncated, "reopen big.bin for truncate") ||
            !check(truncated.get() != nullptr &&
                       truncated->truncate_sync(ext3_truncated_size) == 0,
                   "truncate big.bin") ||
            !check(truncated.get() != nullptr &&
                       truncated->size() == static_cast<long>(ext3_truncated_size),
                   "truncated big.bin size"))
            return 1;

        truncated = {};

        auto prefix = astia::fs::open("/tmp/ext4/big.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(prefix, "reopen truncated big.bin") ||
            !check(prefix.get() != nullptr &&
                       prefix->read(ext3_readback, ext3_payload_size) ==
                           static_cast<long>(ext3_truncated_size),
                   "read truncated big.bin") ||
            !check(verify_payload_prefix(ext3_readback, ext3_truncated_size),
                   "truncated big.bin matches prefix"))
            return 1;

        prefix = {};

        if (!check(astia::fs::make_directory_sync("/tmp/ext4/sub2",
                                                  directory_attributes()) == 0,
                   "mkdir sub2"))
            return 1;

        const char* chunk = "indirect ext3 payload\n";

        const u32 chunk_size = static_cast<u32>(std::strlen(chunk));

        auto data = astia::fs::open("/tmp/ext4/sub2/data",
                                    ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(data, "create sub2/data") ||
            !check(data.get() != nullptr &&
                       data->write(chunk, chunk_size) == static_cast<long>(chunk_size),
                   "write sub2/data"))
            return 1;

        data = {};

        if (!check(astia::fs::rename_path_sync("/tmp/ext4/sub2/data",
                                               "/tmp/ext4/sub2/moved") == 0,
                   "rename sub2/data") ||
            !check(astia::fs::link_path_sync("/tmp/ext4/sub2/moved",
                                             "/tmp/ext4/sub2/moved2") == 0,
                   "link sub2/moved") ||
            !check(astia::fs::make_symlink_sync("moved", "/tmp/ext4/sub2/link",
                                                symlink_attributes()) == 0,
                   "symlink sub2/link"))
            return 1;

        char target[32]{};

        if (!check(astia::fs::read_symlink_sync("/tmp/ext4/sub2/link", target,
                                                sizeof target) == 5,
                   "read sub2/link length") ||
            !check(std::strcmp(target, "moved") == 0, "read sub2/link target"))
            return 1;

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/sub2/moved2", false) == 0,
                   "unlink sub2/moved2") ||
            !check(astia::fs::remove_path_sync("/tmp/ext4/sub2/moved", false) == 0,
                   "unlink sub2/moved") ||
            !check(astia::fs::remove_path_sync("/tmp/ext4/sub2/link", false) == 0,
                   "unlink sub2/link") ||
            !check(astia::fs::remove_path_sync("/tmp/ext4/sub2", true) == 0,
                   "rmdir sub2"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount ext3 image") ||
            !check(fake_device.store(output), "store ext3 image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "ext2-rw") == 0) {
        if (!initialize_runtime())
            return 1;

        auto phase =
            astia::fs::open("/tmp/ext4/phase.bin", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(phase, "create phase.bin") ||
            !check(phase.get() != nullptr &&
                       write_pattern(*phase, legacy_rw_buffer, legacy_rw_payload_size, 0),
                   "write phase.bin") ||
            !check(phase->size() == static_cast<long>(legacy_rw_payload_size),
                   "phase.bin size"))
            return 1;

        phase = {};

        auto reread = astia::fs::open("/tmp/ext4/phase.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(reread, "reopen phase.bin") ||
            !check(reread.get() != nullptr &&
                       reread->read(legacy_rw_buffer, legacy_rw_payload_size) ==
                           static_cast<long>(legacy_rw_payload_size),
                   "read phase.bin") ||
            !check(verify_payload_prefix(legacy_rw_buffer, legacy_rw_payload_size),
                   "phase.bin matches pattern"))
            return 1;

        reread = {};

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/phase.bin", false) == 0,
                   "unlink phase.bin") ||
            !check(astia::fs::node_type_sync("/tmp/ext4/phase.bin") ==
                       astia::fs::directory_unknown,
                   "phase.bin is gone"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount ext2 image") ||
            !check(fake_device.store(output), "store ext2 image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "inline-read") == 0) {
        if (!initialize_runtime())
            return 1;

        if (!check(!astia::fs::read_only_path("/tmp/ext4"),
                   "inline_data mount is writable"))
            return 1;

        struct inline_file {
            const char* path;
            u32         size;
        };

        const inline_file files[] = {
            {"/tmp/ext4/tiny.txt", 30},
            {"/tmp/ext4/small.txt", 100},
            {"/tmp/ext4/block.txt", 200},
        };

        for (const inline_file& entry : files) {
            auto handle = astia::fs::open(entry.path, ASTIA_AIO_O_RDONLY);

            u8 content[200]{};

            if (!check_handle(handle, "open inline file") ||
                !check(handle.get() != nullptr &&
                           handle->size() == static_cast<long>(entry.size),
                       "inline file size") ||
                !check(handle.get() != nullptr && handle->read(content, sizeof content) ==
                                                      static_cast<long>(entry.size),
                       "read inline file") ||
                !check(verify_payload_prefix(content, entry.size), "inline file content"))
                return 1;
        }

        bool nested_seen = false;

        for (u64 index = 0; index < 32; ++index) {
            char name[256]{};

            astia::fs::file_type entry_type{};

            const long rc = astia::fs::read_directory_sync(
                "/tmp/ext4/inl", index, name, sizeof name, &entry_type, nullptr);

            if (rc == 0)
                break;

            if (!check(rc > 0, "enumerate inline /inl"))
                return 1;

            if (std::strcmp(name, "nested.txt") == 0) {
                nested_seen = true;

                if (!check(entry_type == astia::fs::file_type::regular,
                           "inline /inl/nested.txt type"))
                    return 1;
            }
        }

        if (!check(nested_seen, "inline /inl lists nested.txt"))
            return 1;

        if (!check(astia::fs::node_inode("/tmp/ext4/inl/..") == 2,
                   "inline /inl parent is the root inode"))
            return 1;

        const char* nested_text    = "inline nested payload\n";
        const char* dir_text       = "dir nested payload\n";
        const char* nested_paths[] = {"/tmp/ext4/inl/nested.txt",
                                      "/tmp/ext4/dir/nested.txt"};
        const char* nested_texts[] = {nested_text, dir_text};

        for (u32 i = 0; i < 2; ++i) {
            auto nested = astia::fs::open(nested_paths[i], ASTIA_AIO_O_RDONLY);

            char content[64]{};

            if (!check_handle(nested, "open inline nested file") ||
                !check(nested.get() != nullptr &&
                           nested->read(content, sizeof content) ==
                               static_cast<long>(std::strlen(nested_texts[i])),
                       "read inline nested file") ||
                !check(std::strcmp(content, nested_texts[i]) == 0,
                       "inline nested file content"))
                return 1;
        }

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount inline_data image") ||
            !check(fake_device.store(output), "store inline_data image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "inline-rw") == 0) {
        if (!initialize_runtime())
            return 1;

        if (!check(!astia::fs::read_only_path("/tmp/ext4"),
                   "inline_data mount is writable"))
            return 1;

        auto small = astia::fs::open("/tmp/ext4/small.txt", ASTIA_AIO_O_RDWR);

        if (!check_handle(small, "open inline small.txt for rewrite") ||
            !check(write_pattern(*small, inline_rw_buffer, inline_grown_size, 0),
                   "rewrite small.txt"))
            return 1;

        if (!check(small->size() == static_cast<long>(inline_grown_size),
                   "rewritten small.txt size"))
            return 1;

        small = {};

        auto grown = astia::fs::open("/tmp/ext4/small.txt", ASTIA_AIO_O_RDONLY);

        if (!check_handle(grown, "reopen rewritten small.txt") ||
            !check(grown.get() != nullptr &&
                       grown->read(inline_rw_buffer, inline_grown_size) ==
                           static_cast<long>(inline_grown_size),
                   "read rewritten small.txt") ||
            !check(verify_payload_prefix(inline_rw_buffer, inline_grown_size),
                   "rewritten small.txt content"))
            return 1;

        grown = {};

        auto tiny =
            astia::fs::open("/tmp/ext4/tiny.txt", ASTIA_AIO_O_TRUNC | ASTIA_AIO_O_RDWR);

        if (!check_handle(tiny, "open inline tiny.txt with O_TRUNC") ||
            !check(tiny.get() != nullptr && tiny->size() == 0,
                   "O_TRUNC clears inline tiny.txt size") ||
            !check(tiny.get() != nullptr &&
                       write_pattern(*tiny, inline_rw_buffer, inline_tiny_size, 0),
                   "write truncated tiny.txt") ||
            !check(tiny.get() != nullptr &&
                       tiny->size() == static_cast<long>(inline_tiny_size),
                   "rewritten tiny.txt size"))
            return 1;

        tiny = {};

        auto tiny_read = astia::fs::open("/tmp/ext4/tiny.txt", ASTIA_AIO_O_RDONLY);

        if (!check_handle(tiny_read, "reopen truncated tiny.txt") ||
            !check(tiny_read.get() != nullptr &&
                       tiny_read->read(inline_rw_buffer, inline_tiny_size) ==
                           static_cast<long>(inline_tiny_size),
                   "read truncated tiny.txt") ||
            !check(verify_payload_prefix(inline_rw_buffer, inline_tiny_size),
                   "truncated tiny.txt content"))
            return 1;

        tiny_read = {};

        const char* created_text = "inline child payload\n";

        const u32 created_length = static_cast<u32>(std::strlen(created_text));

        auto created = astia::fs::open("/tmp/ext4/inl/new.txt",
                                       ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(created, "create /inl/new.txt") ||
            !check(created.get() != nullptr &&
                       created->write(created_text, created_length) ==
                           static_cast<long>(created_length),
                   "write /inl/new.txt"))
            return 1;

        created = {};

        bool new_seen    = false;
        bool nested_seen = false;

        for (u64 index = 0; index < 32; ++index) {
            char name[256]{};

            astia::fs::file_type entry_type{};

            const long rc = astia::fs::read_directory_sync(
                "/tmp/ext4/inl", index, name, sizeof name, &entry_type, nullptr);

            if (rc == 0)
                break;

            if (!check(rc > 0, "enumerate de-inlined /inl"))
                return 1;

            if (std::strcmp(name, "new.txt") == 0) {
                new_seen = true;

                if (!check(entry_type == astia::fs::file_type::regular,
                           "/inl/new.txt type"))
                    return 1;
            }

            if (std::strcmp(name, "nested.txt") == 0)
                nested_seen = true;
        }

        if (!check(new_seen && nested_seen, "de-inlined /inl lists both entries"))
            return 1;

        auto read_new = astia::fs::open("/tmp/ext4/inl/new.txt", ASTIA_AIO_O_RDONLY);

        char new_read[64]{};

        if (!check_handle(read_new, "read /inl/new.txt") ||
            !check(read_new.get() != nullptr &&
                       read_new->read(new_read, sizeof new_read) ==
                           static_cast<long>(created_length),
                   "read /inl/new.txt content") ||
            !check(std::strcmp(new_read, created_text) == 0,
                   "/inl/new.txt content matches"))
            return 1;

        read_new = {};

        auto block = astia::fs::open("/tmp/ext4/block.txt", ASTIA_AIO_O_RDWR);

        for (u32 i = 0; i < inline_append_size; ++i) {
            inline_rw_buffer[i] = pattern_byte(inline_block_size + i);
        }

        if (!check_handle(block, "open block.txt for append") ||
            !check(block.get() != nullptr &&
                       block->write(inline_rw_buffer, inline_append_size,
                                    inline_block_size) ==
                           static_cast<long>(inline_append_size),
                   "append block.txt") ||
            !check(block.get() != nullptr &&
                       block->size() ==
                           static_cast<long>(inline_block_size + inline_append_size),
                   "appended block.txt size"))
            return 1;

        block = {};

        auto block_read = astia::fs::open("/tmp/ext4/block.txt", ASTIA_AIO_O_RDONLY);

        constexpr u32 block_total = inline_block_size + inline_append_size;

        if (!check_handle(block_read, "reopen appended block.txt") ||
            !check(block_read.get() != nullptr &&
                       block_read->read(inline_rw_buffer, block_total) ==
                           static_cast<long>(block_total),
                   "read appended block.txt") ||
            !check(verify_payload_prefix(inline_rw_buffer, block_total),
                   "appended block.txt content"))
            return 1;

        block_read = {};

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/dir/nested.txt", false) == 0,
                   "unlink de-inlined /dir/nested.txt") ||
            !check(astia::fs::node_type_sync("/tmp/ext4/dir/nested.txt") ==
                       astia::fs::directory_unknown,
                   "/dir/nested.txt is gone"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount mutated inline_data image") ||
            !check(fake_device.store(output), "store mutated inline_data image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "inline-truncate-zero") == 0) {
        if (!initialize_runtime())
            return 1;

        if (!check(!astia::fs::read_only_path("/tmp/ext4"),
                   "inline_data mount is writable"))
            return 1;

        auto small =
            astia::fs::open("/tmp/ext4/small.txt", ASTIA_AIO_O_TRUNC | ASTIA_AIO_O_RDWR);

        if (!check_handle(small, "open inline small.txt with O_TRUNC") ||
            !check(small.get() != nullptr && small->size() == 0,
                   "O_TRUNC clears inline small.txt size"))
            return 1;

        small = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount truncate-zero inline image") ||
            !check(fake_device.store(output), "store truncate-zero inline image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "bigalloc-rw") == 0) {
        if (!initialize_runtime())
            return 1;

        if (!check(!astia::fs::read_only_path("/tmp/ext4"),
                   "bigalloc mount is writable") ||
            !verify_legacy_files(true))
            return 1;

        auto cluster = astia::fs::open("/tmp/ext4/cluster.bin",
                                       ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(cluster, "create cluster.bin") ||
            !check(cluster.get() != nullptr &&
                       write_pattern(*cluster, ext3_buffer, bigalloc_initial_size, 0),
                   "write cluster.bin") ||
            !check(cluster->size() == static_cast<long>(bigalloc_initial_size),
                   "cluster.bin size") ||
            !check(write_pattern(*cluster, ext3_buffer,
                                 bigalloc_appended_size - bigalloc_initial_size,
                                 bigalloc_initial_size),
                   "append cluster.bin") ||
            !check(cluster->size() == static_cast<long>(bigalloc_appended_size),
                   "appended cluster.bin size"))
            return 1;

        cluster = {};

        auto reread = astia::fs::open("/tmp/ext4/cluster.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(reread, "reopen cluster.bin") ||
            !check(reread.get() != nullptr &&
                       reread->read(ext3_readback, bigalloc_appended_size) ==
                           static_cast<long>(bigalloc_appended_size),
                   "read cluster.bin") ||
            !check(verify_payload_prefix(ext3_readback, bigalloc_appended_size),
                   "cluster.bin matches pattern"))
            return 1;

        reread = {};

        auto truncated = astia::fs::open("/tmp/ext4/cluster.bin", ASTIA_AIO_O_RDWR);

        if (!check_handle(truncated, "reopen cluster.bin for truncate") ||
            !check(truncated.get() != nullptr &&
                       truncated->truncate_sync(bigalloc_truncated_size) == 0,
                   "truncate cluster.bin") ||
            !check(truncated.get() != nullptr &&
                       truncated->size() == static_cast<long>(bigalloc_truncated_size),
                   "truncated cluster.bin size"))
            return 1;

        truncated = {};

        auto prefix = astia::fs::open("/tmp/ext4/cluster.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(prefix, "reopen truncated cluster.bin") ||
            !check(prefix.get() != nullptr &&
                       prefix->read(ext3_readback, bigalloc_truncated_size) ==
                           static_cast<long>(bigalloc_truncated_size),
                   "read truncated cluster.bin") ||
            !check(verify_payload_prefix(ext3_readback, bigalloc_truncated_size),
                   "truncated cluster.bin matches prefix"))
            return 1;

        prefix = {};

        if (!check(astia::fs::make_directory_sync("/tmp/ext4/clusterdir",
                                                  directory_attributes()) == 0,
                   "mkdir clusterdir"))
            return 1;

        const char* child_text = "bigalloc cluster child\n";

        const u32 child_length = static_cast<u32>(std::strlen(child_text));

        auto child = astia::fs::open("/tmp/ext4/clusterdir/child.txt",
                                     ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(child, "create clusterdir/child.txt") ||
            !check(child.get() != nullptr && child->write(child_text, child_length) ==
                                                 static_cast<long>(child_length),
                   "write clusterdir/child.txt"))
            return 1;

        child = {};

        auto child_read =
            astia::fs::open("/tmp/ext4/clusterdir/child.txt", ASTIA_AIO_O_RDONLY);

        char child_back[64]{};

        if (!check_handle(child_read, "reopen clusterdir/child.txt") ||
            !check(child_read.get() != nullptr &&
                       child_read->read(child_back, sizeof child_back) ==
                           static_cast<long>(child_length),
                   "read clusterdir/child.txt") ||
            !check(std::strcmp(child_back, child_text) == 0,
                   "clusterdir/child.txt content"))
            return 1;

        child_read = {};

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/clusterdir/child.txt", false) ==
                       0,
                   "unlink clusterdir/child.txt") ||
            !check(astia::fs::node_type_sync("/tmp/ext4/clusterdir/child.txt") ==
                       astia::fs::directory_unknown,
                   "clusterdir/child.txt is gone"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount bigalloc image") ||
            !check(fake_device.store(output), "store bigalloc image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "verity-gate") == 0) {
        if (!initialize_runtime())
            return 1;

        auto created =
            astia::fs::open("/tmp/ext4/verity.bin", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(created, "create verity.bin") ||
            !check(created.get() != nullptr &&
                       write_pattern(*created, verity_buffer, verity_pattern_size, 0),
                   "write verity.bin"))
            return 1;

        created = {};

        const u32 inode_number =
            static_cast<u32>(astia::fs::node_inode("/tmp/ext4/verity.bin"));

        if (!check(inode_number != 0, "verity.bin inode") ||
            !check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount verity fixture"))
            return 1;

        astia::ext4::volume volume;

        if (!check(open_volume(volume, true), "open verity fixture volume") ||
            !check(set_verity_flag(volume, inode_number), "set verity inode flag"))
            return 1;

        if (!check(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0,
                   "remount verity fixture"))
            return 1;

        auto reader = astia::fs::open("/tmp/ext4/verity.bin", ASTIA_AIO_O_RDONLY);

        const long read_result = reader.get() != nullptr
                                     ? reader->read(verity_buffer, verity_pattern_size)
                                     : -1;

        std::printf("VERITY_READ %ld\n", read_result);

        if (!check_handle(reader, "reopen verity.bin") ||
            !check(read_result == static_cast<long>(verity_pattern_size),
                   "read verity.bin") ||
            !check(verify_payload_prefix(verity_buffer, verity_pattern_size),
                   "verity.bin content"))
            return 1;

        reader = {};

        auto writer = astia::fs::open("/tmp/ext4/verity.bin", ASTIA_AIO_O_RDWR);

        const u8   marker = 0x5A;
        const long write_result =
            writer.get() != nullptr ? writer->write(&marker, 1, 0) : 0;
        const long truncate_result =
            writer.get() != nullptr ? writer->truncate_sync(0) : 0;

        std::printf("VERITY_WRITE %s\n",
                    write_result == -EPERM ? "-EPERM" : "unexpected");
        std::printf("VERITY_TRUNCATE %s\n",
                    truncate_result == -EPERM ? "-EPERM" : "unexpected");

        if (!check_handle(writer, "open verity.bin for write") ||
            !check(write_result == -EPERM, "write on verity inode returns EPERM") ||
            !check(truncate_result == -EPERM, "truncate on verity inode returns EPERM"))
            return 1;

        auto* owner = static_cast<astia::ext4::mount*>(writer->mount_owner());

        astia::ext4::volume       view;
        astia::ext4::inode_record record;

        if (!check(owner != nullptr, "verity mount owner") ||
            !check(open_volume(view, false), "open verity volume for async check") ||
            !check(view.read_inode(inode_number, record), "read verity inode record"))
            return 1;

        auto async = owner->write_file_async(record, &marker, 1, 0, {});

        for (u32 i = 0; i < 64 && !async.done(); ++i) {
            async.resume();
        }

        const long async_result =
            async.done() && async.value() != nullptr ? *async.value() : 0;

        std::printf("VERITY_ASYNC_WRITE %s\n",
                    async_result == -EPERM ? "-EPERM" : "unexpected");

        if (!check(async_result == -EPERM, "async write on verity inode returns EPERM"))
            return 1;

        writer = {};

        long open_error = 0;

        auto truncating = astia::fs::open(
            "/tmp/ext4/verity.bin", ASTIA_AIO_O_TRUNC | ASTIA_AIO_O_RDWR, &open_error);

        std::printf("VERITY_OPEN_TRUNC %s\n",
                    open_error == -EPERM ? "-EPERM" : "unexpected");

        if (!check(truncating.get() == nullptr && open_error == -EPERM,
                   "O_TRUNC open on verity inode returns EPERM"))
            return 1;

        auto after = astia::fs::open("/tmp/ext4/verity.bin", ASTIA_AIO_O_RDONLY);

        const long after_size = after.get() != nullptr ? after->size() : -1;

        if (!check_handle(after, "reopen verity.bin after refused truncate") ||
            !check(after_size == static_cast<long>(verity_pattern_size),
                   "verity.bin size unchanged") ||
            !check(after.get() != nullptr &&
                       after->read(verity_buffer, verity_pattern_size) ==
                           static_cast<long>(verity_pattern_size) &&
                       verify_payload_prefix(verity_buffer, verity_pattern_size),
                   "verity.bin content unchanged"))
            return 1;

        after = {};

        const long chmod_result = astia::fs::chmod_path_sync(
            "/tmp/ext4/verity.bin", astia::fs::file_permissions(0600));

        std::printf("VERITY_CHMOD %ld\n", chmod_result);

        if (!check(chmod_result == 0, "chmod on verity inode succeeds"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount verity fixture output") ||
            !check(fake_device.store(output), "store verity fixture output"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "bigalloc-mark-uninit") == 0) {
        if (argc < 5) {
            std::printf("usage: %s INPUT OUTPUT %s GROUP\n", argv[0], mode);

            return 2;
        }

        const u32 group = static_cast<u32>(std::strtoul(argv[4], nullptr, 10));

        astia::ext4::volume volume;

        if (!check(open_volume(volume, true), "open volume for BLOCK_UNINIT marking") ||
            !check(group < volume.group_count(), "BLOCK_UNINIT group in range"))
            return 1;

        astia::ext4::group_descriptor descriptor;

        if (!check(volume.read_group(group, descriptor), "read BLOCK_UNINIT group") ||
            !check((descriptor.flags() & astia::ext4::group_flag_block_uninit) == 0,
                   "group is not already BLOCK_UNINIT"))
            return 1;

        const u16 flags_before = descriptor.flags();

        descriptor.set_flags(
            static_cast<u16>(descriptor.flags() | astia::ext4::group_flag_block_uninit));

        if (!check(volume.write_group(group, descriptor), "write BLOCK_UNINIT group"))
            return 1;

        std::printf("GROUP %u FLAGS 0x%04x -> 0x%04x\n", group, flags_before,
                    descriptor.flags());

        if (!check(fake_device.store(output), "store BLOCK_UNINIT image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "bigalloc-fill") == 0) {
        if (!initialize_runtime())
            return 1;

        auto handle =
            astia::fs::open("/tmp/ext4/uninit.bin", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(handle, "create uninit.bin") || handle.get() == nullptr)
            return 1;

        u64 offset = 0;

        while (offset < bigalloc_uninit_file_size) {
            const u32 remaining = static_cast<u32>(bigalloc_uninit_file_size - offset);
            const u32 amount    = remaining < bigalloc_uninit_chunk_size
                                      ? remaining
                                      : bigalloc_uninit_chunk_size;

            if (!check(write_pattern_chunk(*handle, offset, amount),
                       "write uninit.bin chunk"))
                return 1;

            offset += amount;
        }

        if (!check(handle->size() == static_cast<long>(bigalloc_uninit_file_size),
                   "uninit.bin size"))
            return 1;

        handle = {};

        auto reader = astia::fs::open("/tmp/ext4/uninit.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(reader, "reopen uninit.bin") || reader.get() == nullptr)
            return 1;

        offset = 0;

        while (offset < bigalloc_uninit_file_size) {
            const u32 remaining = static_cast<u32>(bigalloc_uninit_file_size - offset);
            const u32 amount    = remaining < bigalloc_uninit_chunk_size
                                      ? remaining
                                      : bigalloc_uninit_chunk_size;

            if (!check(verify_pattern_chunk(*reader, offset, amount),
                       "uninit.bin chunk content"))
                return 1;

            offset += amount;
        }

        reader = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount BLOCK_UNINIT image") ||
            !check(fake_device.store(output), "store BLOCK_UNINIT output"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (!initialize_runtime())
        return 1;

    if (std::strcmp(mode, "mount-count") == 0) {
        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount mount-count ext4") ||
            !check(fake_device.store(output), "store mount-count image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "legacy-unlink") == 0) {
        auto legacy = astia::fs::open("/tmp/ext4/legacy.bin", ASTIA_AIO_O_RDONLY);

        if (!check_handle(legacy, "open legacy.bin") ||
            !check(legacy.get() != nullptr &&
                       legacy->size() == static_cast<long>(legacy_unlink_payload_size),
                   "legacy.bin size") ||
            !check(legacy.get() != nullptr &&
                       legacy->read(legacy_buffer, legacy_unlink_payload_size) ==
                           static_cast<long>(legacy_unlink_payload_size),
                   "read legacy.bin") ||
            !check(verify_payload_prefix(legacy_buffer, legacy_unlink_payload_size),
                   "legacy.bin matches pattern"))
            return 1;

        legacy = {};

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/legacy.bin", false) == 0,
                   "unlink legacy.bin") ||
            !check(astia::fs::node_type_sync("/tmp/ext4/legacy.bin") ==
                       astia::fs::directory_unknown,
                   "legacy.bin is gone"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount unlinked legacy image") ||
            !check(fake_device.store(output), "store unlinked legacy image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    for (u32 i = 0; i < payload_size; ++i) {
        payload[i] = pattern_byte(i);
    }

    if (std::strcmp(mode, "quota-write") == 0) {
        if (std::getenv("EXT4_QUOTA_FAIL_RECONCILE") != nullptr)
            astia::ext4::mount::test_set_quota_reconcile_failure(true);

        auto large = astia::fs::open("/tmp/ext4/quota-large.bin",
                                     ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(large, "create quota-large.bin") ||
            !check(large.get() != nullptr && large->write(payload, payload_size) ==
                                                 static_cast<long>(payload_size),
                   "write quota-large.bin"))
            return 1;

        large = {};

        if (!check(astia::fs::chown_path_sync("/tmp/ext4/quota-large.bin",
                                              astia::uid_t(1001),
                                              astia::gid_t(1001)) == 0,
                   "chown quota-large.bin"))
            return 1;

        auto truncated = astia::fs::open("/tmp/ext4/quota-truncated.bin",
                                         ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(truncated, "create quota-truncated.bin") ||
            !check(truncated.get() != nullptr &&
                       truncated->write(payload, 65536) == 65536,
                   "write quota-truncated.bin") ||
            !check(truncated.get() != nullptr && truncated->truncate_sync(1024) == 0,
                   "truncate quota-truncated.bin"))
            return 1;

        truncated = {};

        auto victim = astia::fs::open("/tmp/ext4/quota-unlink.bin",
                                      ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        const u8 victim_byte = 0x51;

        if (!check_handle(victim, "create quota-unlink.bin") ||
            !check(victim.get() != nullptr && victim->write(&victim_byte, 1) == 1,
                   "write quota-unlink.bin"))
            return 1;

        victim = {};

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/quota-unlink.bin", false) == 0,
                   "unlink quota-unlink.bin") ||
            !check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount quota-write image") ||
            !check(fake_device.store(output), "store quota-write image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "crash") == 0 || std::strcmp(mode, "crash-checkpoint") == 0) {
        if (!check(astia::fs::make_directory_sync("/tmp/ext4/crash",
                                                  directory_attributes()) == 0,
                   "mkdir crash"))
            return 1;

        auto keep = astia::fs::open("/tmp/ext4/crash/keep.txt",
                                    ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        const u8 seed = 0xA5;

        if (!check_handle(keep, "create crash/keep.txt") ||
            !check(keep.get() != nullptr && keep->write(&seed, 1) == 1,
                   "write crash/keep.txt seed byte"))
            return 1;

        if (std::strcmp(mode, "crash-checkpoint") == 0)
            astia::ext4::journal::test_set_crash_after_checkpoint(true);
        else
            astia::ext4::journal::test_set_crash_after_commit(true);

        u8 crash_data[8192];

        for (u32 i = 0; i < sizeof crash_data; ++i) {
            crash_data[i] = pattern_byte(i);
        }

        const long written = keep->write(crash_data, sizeof crash_data, 0);

        const long synced = keep.get() != nullptr ? keep->sync() : -1;

        if (!check(written == static_cast<long>(sizeof crash_data) || written == -EIO,
                   "crash write attempted") ||
            !check(synced == 0 || synced == -EIO, "sync crash write"))
            return 1;

        keep = {};

        if (!check(fake_device.store(output), "store crash image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "recover") == 0) {
        auto keep = astia::fs::open("/tmp/ext4/crash/keep.txt", ASTIA_AIO_O_RDONLY);

        if (!check_handle(keep, "open recovered crash/keep.txt") ||
            !check(keep.get() != nullptr && keep->size() == 8192,
                   "recovered keep.txt size") ||
            !check(keep.get() != nullptr && keep->read(readback, 8192) == 8192,
                   "read recovered keep.txt"))
            return 1;

        for (u32 i = 0; i < 8192; ++i) {
            if (!check(readback[i] == pattern_byte(i), "recovered keep.txt pattern"))
                return 1;
        }

        keep = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount recovered ext4") ||
            !check(fake_device.store(output), "store recovered image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "crash-orphan") == 0) {
        u8 crash_data[4096];

        for (u32 i = 0; i < sizeof crash_data; ++i) {
            crash_data[i] = pattern_byte(i);
        }

        auto victim = astia::fs::open("/tmp/ext4/crashdir/victim",
                                      ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check_handle(victim, "create crashdir/victim") ||
            !check(victim.get() != nullptr &&
                       victim->write(crash_data, sizeof crash_data) ==
                           static_cast<long>(sizeof crash_data),
                   "write crashdir/victim") ||
            !check(victim.get() != nullptr && victim->sync() == 0,
                   "sync crashdir/victim"))
            return 1;

        astia::ext4::journal::test_set_crash_after_commit(true);

        if (!check(astia::fs::remove_path_sync("/tmp/ext4/crashdir/victim", false) == 0,
                   "deferred unlink of crashdir/victim"))
            return 1;

        const long synced = victim.get() != nullptr ? victim->sync() : -1;

        if (!check(synced == 0 || synced == -EIO, "sync crashed orphan unlink"))
            return 1;

        if (!check(fake_device.store(output), "store crashed orphan image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "recover-orphan") == 0) {
        auto victim = astia::fs::open("/tmp/ext4/crashdir/victim", ASTIA_AIO_O_RDONLY);

        if (!check(victim.get() == nullptr, "unlinked orphan is gone after recovery"))
            return 1;

        bool seen = false;

        for (u64 index = 0; index < 64; ++index) {
            char entry_name[256]{};

            astia::fs::file_type entry_type{};

            const long rc =
                astia::fs::read_directory_sync("/tmp/ext4/crashdir", index, entry_name,
                                               sizeof entry_name, &entry_type, nullptr);

            if (rc == 0)
                break;

            if (!check(rc > 0, "enumerate crashdir after recovery"))
                return 1;

            if (std::strcmp(entry_name, "victim") == 0)
                seen = true;
        }

        if (!check(!seen, "orphan name absent from crashdir after recovery"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount recovered orphan ext4") ||
            !check(fake_device.store(output), "store recovered orphan image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "indexed") == 0) {
        if (!check(astia::fs::make_directory_sync("/tmp/ext4/other",
                                                  directory_attributes()) == 0,
                   "mkdir /other") ||
            !check(astia::fs::rename_path_sync("/tmp/ext4/big", "/tmp/ext4/other/big") ==
                       0,
                   "rename indexed /big into /other"))
            return 1;

        bool known_seen = false;

        for (u64 index = 0; index < 2048; ++index) {
            char entry_name[256]{};

            astia::fs::file_type entry_type{};

            const long rc =
                astia::fs::read_directory_sync("/tmp/ext4/other/big", index, entry_name,
                                               sizeof entry_name, &entry_type, nullptr);

            if (rc == 0)
                break;

            if (!check(rc > 0, "enumerate indexed /big"))
                return 1;

            if (std::strcmp(entry_name, "known.txt") == 0)
                known_seen = true;
        }

        if (!check(known_seen, "known file visible in indexed /big"))
            return 1;

        const char* known_text = "indexed fixture known payload\n";

        const u32 known_length = static_cast<u32>(std::strlen(known_text));

        auto known = astia::fs::open("/tmp/ext4/other/big/known.txt", ASTIA_AIO_O_RDONLY);

        char known_read[64]{};

        if (!check_handle(known, "open known.txt in indexed /other/big") ||
            !check(known.get() != nullptr && known->read(known_read, sizeof known_read) ==
                                                 static_cast<long>(known_length),
                   "read known.txt") ||
            !check(std::strcmp(known_read, known_text) == 0, "known.txt content"))
            return 1;

        known = {};

        const char* added_text = "added to indexed directory\n";

        const u32 added_length = static_cast<u32>(std::strlen(added_text));

        auto added = astia::fs::open("/tmp/ext4/other/big/added.txt",
                                     ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(added, "create /other/big/added.txt") ||
            !check(added.get() != nullptr && added->write(added_text, added_length) ==
                                                 static_cast<long>(added_length),
                   "write /other/big/added.txt"))
            return 1;

        added = {};

        const char* second_text = "second indexed insertion\n";

        const u32 second_length = static_cast<u32>(std::strlen(second_text));

        auto second = astia::fs::open("/tmp/ext4/other/big/added2.txt",
                                      ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(second, "create /other/big/added2.txt") ||
            !check(second.get() != nullptr && second->write(second_text, second_length) ==
                                                  static_cast<long>(second_length),
                   "write /other/big/added2.txt"))
            return 1;

        second = {};

        constexpr u32 created_count = 200;

        for (u32 i = 0; i < created_count; ++i) {
            char path[64];
            char text[64];

            std::snprintf(path, sizeof path, "/tmp/ext4/other/big/new-%03u.txt",
                          static_cast<unsigned>(i));
            std::snprintf(text, sizeof text, "indexed payload %03u\n",
                          static_cast<unsigned>(i));

            auto created = astia::fs::open(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

            if (!check_handle(created, "create indexed payload file") ||
                !check(created.get() != nullptr &&
                           created->write(text, static_cast<u32>(std::strlen(text))) ==
                               static_cast<long>(std::strlen(text)),
                       "write indexed payload file"))
                return 1;
        }

        for (u32 i = 0; i < created_count; ++i) {
            char path[64];
            char text[64];
            char read_text[64]{};

            std::snprintf(path, sizeof path, "/tmp/ext4/other/big/new-%03u.txt",
                          static_cast<unsigned>(i));
            std::snprintf(text, sizeof text, "indexed payload %03u\n",
                          static_cast<unsigned>(i));

            auto created = astia::fs::open(path, ASTIA_AIO_O_RDONLY);

            if (!check_handle(created, "reopen indexed payload file") ||
                !check(created.get() != nullptr &&
                           created->read(read_text, sizeof read_text) ==
                               static_cast<long>(std::strlen(text)),
                       "read indexed payload file") ||
                !check(std::strcmp(read_text, text) == 0, "indexed payload file content"))
                return 1;
        }

        const char* sample_path = std::getenv("EXT4_INDEXED_SAMPLES");

        u32 sample_count = 0;

        if (sample_path != nullptr && sample_path[0] != '\0') {
            std::FILE* samples = std::fopen(sample_path, "r");

            if (!check(samples != nullptr, "open indexed sample list"))
                return 1;

#if defined(ASTIA_EXT4_TEST_HOOKS)
            astia::ext4::directory_test_reset_indexed_hits();
#endif

            char sample[256];

            while (std::fgets(sample, sizeof sample, samples) != nullptr) {
                usz end = std::strlen(sample);

                while (end > 0 && (sample[end - 1] == '\n' || sample[end - 1] == '\r')) {
                    sample[--end] = '\0';
                }

                if (end == 0)
                    continue;

                char path[512];

                std::snprintf(path, sizeof path, "/tmp/ext4/other/big/%s", sample);

                auto found = astia::fs::open(path, ASTIA_AIO_O_RDONLY);

                if (!check_handle(found, "open indexed leaf sample") ||
                    !check(astia::fs::node_type_sync(path) == astia::fs::directory_reg,
                           "indexed leaf sample type")) {
                    std::fclose(samples);

                    return 1;
                }

                ++sample_count;
            }

            std::fclose(samples);

            if (!check(sample_count >= 2, "indexed samples span leaves"))
                return 1;

#if defined(ASTIA_EXT4_TEST_HOOKS)
            const u64 indexed_hits = astia::ext4::directory_test_indexed_hits();

            std::printf("INDEXED_HITS %llu\n",
                        static_cast<unsigned long long>(indexed_hits));

            if (!check(indexed_hits > 0, "indexed samples used the HTree lookup"))
                return 1;
#endif
        }

        auto missing =
            astia::fs::open("/tmp/ext4/other/big/does-not-exist", ASTIA_AIO_O_RDONLY);

        if (!check(missing.get() == nullptr,
                   "missing name absent from indexed directory"))
            return 1;

        missing = {};

        auto verify_added =
            astia::fs::open("/tmp/ext4/other/big/added.txt", ASTIA_AIO_O_RDONLY);

        char added_read[64]{};

        if (!check_handle(verify_added, "reopen /other/big/added.txt") ||
            !check(verify_added.get() != nullptr &&
                       verify_added->read(added_read, sizeof added_read) ==
                           static_cast<long>(added_length),
                   "read /other/big/added.txt") ||
            !check(std::strcmp(added_read, added_text) == 0,
                   "/other/big/added.txt content"))
            return 1;

        verify_added = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount indexed ext4") ||
            !check(fake_device.store(output), "store indexed image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "indexed-unlink") == 0) {
        const char* victims[] = {
            "/tmp/ext4/other/big/new-000.txt", "/tmp/ext4/other/big/new-050.txt",
            "/tmp/ext4/other/big/new-199.txt", "/tmp/ext4/other/big/added.txt"};

        for (const char* victim : victims) {
            if (!check(astia::fs::remove_path_sync(victim, false) == 0,
                       "unlink indexed entry"))
                return 1;

            auto gone = astia::fs::open(victim, ASTIA_AIO_O_RDONLY);

            if (!check(gone.get() == nullptr, "unlinked indexed name absent"))
                return 1;
        }

        const char* survivors[] = {
            "/tmp/ext4/other/big/new-001.txt", "/tmp/ext4/other/big/new-100.txt",
            "/tmp/ext4/other/big/new-198.txt", "/tmp/ext4/other/big/known.txt"};

        for (const char* survivor : survivors) {
            auto found = astia::fs::open(survivor, ASTIA_AIO_O_RDONLY);

            if (!check_handle(found, "survivor after indexed unlink"))
                return 1;
        }

        const char* known_text = "indexed fixture known payload\n";

        auto known = astia::fs::open(survivors[3], ASTIA_AIO_O_RDONLY);

        char known_read[64]{};

        if (!check_handle(known, "reopen known after indexed unlink") ||
            !check(known.get() != nullptr &&
                       known->read(known_read, sizeof known_read) ==
                           static_cast<long>(std::strlen(known_text)),
                   "read known after indexed unlink") ||
            !check(std::strcmp(known_read, known_text) == 0,
                   "known content after indexed unlink"))
            return 1;

        known = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount indexed unlink ext4") ||
            !check(fake_device.store(output), "store indexed unlink image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "indexed-rename") == 0) {
        const char* outsider_text = "outsider renamed into an indexed directory\n";

        if (!write_text_file("/tmp/ext4/outsider.txt", outsider_text) ||
            !check(astia::fs::rename_path_sync("/tmp/ext4/outsider.txt",
                                               "/tmp/ext4/other/big/outsider.txt") == 0,
                   "rename /outsider.txt into indexed /other/big") ||
            !read_text_file("/tmp/ext4/other/big/outsider.txt", outsider_text,
                            "renamed outsider content") ||
            !check(astia::fs::open("/tmp/ext4/outsider.txt", ASTIA_AIO_O_RDONLY).get() ==
                       nullptr,
                   "old outsider path is gone"))
            return 1;

        const char* known_text = "indexed fixture known payload\n";

        if (!check(astia::fs::rename_path_sync("/tmp/ext4/other/big/known.txt",
                                               "/tmp/ext4/other/big/new-002.txt") == 0,
                   "replace an indexed entry by rename") ||
            !read_text_file("/tmp/ext4/other/big/new-002.txt", known_text,
                            "replacement holds the renamed payload") ||
            !check(astia::fs::open("/tmp/ext4/other/big/known.txt", ASTIA_AIO_O_RDONLY)
                           .get() == nullptr,
                   "renamed source name is gone"))
            return 1;

        const char* inside_text = "inside the moved directory\n";

        if (!check(astia::fs::make_directory_sync("/tmp/ext4/movein",
                                                  directory_attributes()) == 0,
                   "mkdir /movein") ||
            !write_text_file("/tmp/ext4/movein/inside.txt", inside_text))
            return 1;

        const u64 movein_inode = astia::fs::node_inode("/tmp/ext4/movein");

        const u64 big_inode = astia::fs::node_inode("/tmp/ext4/other/big");

        if (!check(movein_inode != 0 && big_inode != 0,
                   "capture moved directory inodes") ||
            !check(astia::fs::rename_path_sync("/tmp/ext4/movein",
                                               "/tmp/ext4/other/big/movein-dir") == 0,
                   "rename /movein into indexed /other/big") ||
            !check(astia::fs::node_inode("/tmp/ext4/other/big/movein-dir") ==
                       movein_inode,
                   "moved directory keeps its inode") ||
            !read_text_file("/tmp/ext4/other/big/movein-dir/inside.txt", inside_text,
                            "moved directory payload"))
            return 1;

        if (!check(astia::fs::make_directory_sync("/tmp/ext4/other/leafdir",
                                                  directory_attributes()) == 0,
                   "mkdir /other/leafdir") ||
            !write_text_file("/tmp/ext4/other/leafdir/nested.txt", "leaf payload\n"))
            return 1;

        auto leaf = astia::fs::open_directory("/tmp/ext4/other/leafdir");

        if (!check_handle(leaf, "open /other/leafdir as a directory"))
            return 1;

        const u64 leaf_inode = astia::fs::node_inode(*leaf);

        if (!check(leaf_inode != 0, "capture leafdir inode") ||
            !check(astia::fs::rename_path_sync("/tmp/ext4/other/leafdir",
                                               "/tmp/ext4/other/leafdir2") == 0,
                   "rename open /other/leafdir"))
            return 1;

        char path[astia::fs::path_max]{};

        if (!check(astia::fs::directory_path(*leaf, path, sizeof path) == 0,
                   "directory_path after the rename") ||
            !check(std::strcmp(path, "/tmp/ext4/other/leafdir2") == 0,
                   "directory_path follows the renamed directory"))
            return 1;

        auto* owner = leaf->mount_owner();

        char relative[astia::fs::path_max]{};

        if (!check(owner != nullptr &&
                       owner->node_path(leaf_inode, relative, sizeof relative) == 0,
                   "node_path resolves the renamed directory") ||
            !check(std::strcmp(relative, "/other/leafdir2") == 0,
                   "node_path returns the mount-relative path"))
            return 1;

        std::printf("PATH_OK %s\n", relative);

        char moved_path[astia::fs::path_max]{};

        if (!check(owner->node_path(movein_inode, moved_path, sizeof moved_path) == 0,
                   "node_path resolves the moved directory") ||
            !check(std::strcmp(moved_path, "/other/big/movein-dir") == 0,
                   "node_path returns the moved directory path"))
            return 1;

        std::printf("NODE_PATH_MOVED %s\n", moved_path);

        if (!write_text_file("/tmp/ext4/ghost.txt", "ghost payload\n"))
            return 1;

        const u64 ghost_inode = astia::fs::node_inode("/tmp/ext4/ghost.txt");

        if (!check(ghost_inode != 0, "capture ghost inode") ||
            !check(astia::fs::remove_path_sync("/tmp/ext4/ghost.txt", false) == 0,
                   "unlink ghost"))
            return 1;

        char ghost_path[16]{};

        const long ghost_result =
            owner->node_path(ghost_inode, ghost_path, sizeof ghost_path);

        std::printf("NODE_PATH_GHOST %ld\n", ghost_result);

        if (!check(ghost_result == -ENOENT, "node_path rejects an unlinked inode"))
            return 1;

        char root_path[4]{};
        char small[4]{};

        if (!check(owner->node_path(2, root_path, sizeof root_path) == 0 &&
                       std::strcmp(root_path, "/") == 0,
                   "node_path maps the root inode to /") ||
            !check(owner->node_path(2, root_path, 1) == -ENAMETOOLONG,
                   "node_path reports a short buffer for the root") ||
            !check(owner->node_path(leaf_inode, small, sizeof small) == -ENAMETOOLONG,
                   "node_path reports a short buffer"))
            return 1;

        const char* free_env = std::getenv("EXT4_NODE_PATH_FREE_INODE");

        const u64 free_inode =
            free_env != nullptr ? std::strtoull(free_env, nullptr, 10) : 0xFFFFFFFEull;

        char free_path[16]{};

        if (!check(owner->node_path(free_inode, free_path, sizeof free_path) == -ENOENT,
                   "node_path rejects a free inode"))
            return 1;

        leaf = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount indexed rename ext4"))
            return 1;

        {
            astia::ext4::volume       probe;
            astia::ext4::inode_record moved;

            u32 parent = 0;

            if (!check(open_volume(probe, false), "open volume for the moved .. entry") ||
                !check(probe.read_inode(static_cast<u32>(movein_inode), moved),
                       "read the moved directory inode") ||
                !check(astia::ext4::directory::parent_inode(probe, moved, parent),
                       "read the moved directory .. entry") ||
                !check(parent == static_cast<u32>(big_inode),
                       "moved directory .. names the indexed parent"))
                return 1;
        }

        if (!check(fake_device.store(output), "store indexed rename image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "same-parent-setup") == 0) {
        if (!check(astia::fs::make_directory_sync("/tmp/ext4/same",
                                                  directory_attributes()) == 0,
                   "mkdir /same") ||
            !check(astia::fs::make_directory_sync("/tmp/ext4/same/a",
                                                  directory_attributes()) == 0,
                   "mkdir /same/a") ||
            !check(astia::fs::make_directory_sync("/tmp/ext4/same/b",
                                                  directory_attributes()) == 0,
                   "mkdir /same/b"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount same-parent setup") ||
            !check(fake_device.store(output), "store same-parent setup image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    if (std::strcmp(mode, "same-parent-replace") == 0) {
        const u64 source_inode = astia::fs::node_inode("/tmp/ext4/same/a");

        if (!check(source_inode != 0, "capture same-parent source inode") ||
            !check(astia::fs::rename_path_sync("/tmp/ext4/same/a", "/tmp/ext4/same/b") ==
                       0,
                   "replace an empty same-parent directory") ||
            !check(astia::fs::node_inode("/tmp/ext4/same/b") == source_inode,
                   "replacement keeps the source directory") ||
            !check(astia::fs::node_type_sync("/tmp/ext4/same/a") ==
                       astia::fs::directory_unknown,
                   "renamed source name is gone"))
            return 1;

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0,
                   "unmount same-parent replace") ||
            !check(fake_device.store(output), "store same-parent replace image"))
            return 1;

        std::printf("OK\n");

        return 0;
    }

    auto hello = astia::fs::open("/tmp/ext4/hello", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    if (!check_handle(hello, "create hello") ||
        !check(hello.get() != nullptr &&
                   hello->write(payload, payload_size) == static_cast<long>(payload_size),
               "write hello payload"))
        return 1;

    const u64 hello_inode = astia::fs::node_inode("/tmp/ext4/hello");

    hello = {};

    auto reopened = astia::fs::open("/tmp/ext4/hello", ASTIA_AIO_O_RDONLY);

    if (!check_handle(reopened, "reopen hello") ||
        !check(reopened.get() != nullptr && reopened->read(readback, payload_size) ==
                                                static_cast<long>(payload_size),
               "read hello payload") ||
        !check(verify_payload_prefix(readback, payload_size), "hello payload matches") ||
        !check(astia::fs::node_inode("/tmp/ext4/hello") == hello_inode,
               "hello inode is stable"))
        return 1;

    reopened = {};

    auto grow  = astia::fs::open("/tmp/ext4/hello", ASTIA_AIO_O_RDWR);
    auto stale = astia::fs::open("/tmp/ext4/hello", ASTIA_AIO_O_RDWR);

    if (!check_handle(grow, "open hello for growth") ||
        !check_handle(stale, "open hello second handle") ||
        !check(grow->truncate_sync(200000) == 0, "grow hello through first handle"))
        return 1;

    const u8 marker = 0x5A;

    if (!check(stale->write(&marker, 1, 150000) == 1, "write through second handle") ||
        !check(grow->size() == 200000, "first handle sees grown size") ||
        !check(stale->size() == 200000, "second handle keeps grown size"))
        return 1;

    u8 seen = 0;

    if (!check(grow->read(&seen, 1, 150000) == 1, "read marker byte") ||
        !check(seen == marker, "marker byte landed"))
        return 1;

    grow  = {};
    stale = {};

    if (!check(astia::fs::make_directory_sync("/tmp/ext4/sub", directory_attributes()) ==
                   0,
               "mkdir sub"))
        return 1;

    auto data =
        astia::fs::open("/tmp/ext4/sub/data", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    const char* chunk = "journaled ext4 payload\n";

    const u32 chunk_length = static_cast<u32>(std::strlen(chunk));

    if (!check_handle(data, "create sub/data"))
        return 1;

    for (u32 i = 0; i < 8; ++i) {
        if (!check(data->write(chunk, chunk_length) == static_cast<long>(chunk_length),
                   "write sub/data chunk"))
            return 1;
    }

    data = {};

    if (!check(astia::fs::rename_path_sync("/tmp/ext4/sub/data", "/tmp/ext4/sub/moved") ==
                   0,
               "rename data to moved") ||
        !check(astia::fs::link_path_sync("/tmp/ext4/sub/moved", "/tmp/ext4/sub/moved2") ==
                   0,
               "hard link moved to moved2") ||
        !check(astia::fs::make_symlink_sync("moved", "/tmp/ext4/sub/link",
                                            symlink_attributes()) == 0,
               "create symlink"))
        return 1;

    char target[32]{};

    if (!check(astia::fs::read_symlink_sync("/tmp/ext4/sub/link", target,
                                            sizeof target) == 5,
               "read symlink length") ||
        !check(std::strcmp(target, "moved") == 0, "read symlink target") ||
        !check(astia::fs::chmod_path_sync("/tmp/ext4/sub/moved",
                                          astia::fs::file_permissions(0640)) == 0,
               "chmod moved"))
        return 1;

    if (!check(astia::fs::node_mode("/tmp/ext4/sub/moved").permissions().raw() == 0640,
               "moved mode is 0640"))
        return 1;

    auto linked = astia::fs::open("/tmp/ext4/sub/moved", ASTIA_AIO_O_RDONLY);

    if (!check(linked.get() != nullptr && linked->parent() &&
                   linked->parent()->nlink() == 2,
               "moved has two links"))
        return 1;

    linked = {};

    auto truncating = astia::fs::open("/tmp/ext4/hello", ASTIA_AIO_O_RDWR);

    if (!check_handle(truncating, "open hello for truncate") ||
        !check(truncating.get() != nullptr && truncating->truncate_sync(1500) == 0,
               "truncate hello") ||
        !check(truncating.get() != nullptr && truncating->size() == 1500,
               "hello is 1500 bytes"))
        return 1;

    if (!check(truncating->read(readback, 1500) == 1500, "read truncated hello") ||
        !check(verify_payload_prefix(readback, 1500), "truncated hello matches prefix"))
        return 1;

    truncating = {};

    if (!check(astia::fs::remove_path_sync("/tmp/ext4/sub/moved2", false) == 0,
               "unlink moved2") ||
        !check(astia::fs::remove_path_sync("/tmp/ext4/sub/moved", false) == 0,
               "unlink moved") ||
        !check(astia::fs::remove_path_sync("/tmp/ext4/sub/link", false) == 0,
               "unlink link") ||
        !check(astia::fs::remove_path_sync("/tmp/ext4/sub", true) == 0, "rmdir sub") ||
        !check(astia::fs::remove_path_sync("/tmp/ext4/hello", false) == 0,
               "unlink hello"))
        return 1;

    char root_names[20][61]{};

    for (u32 i = 0; i < 20; ++i) {
        root_names[i][0] = 'r';
        root_names[i][1] = 'o';
        root_names[i][2] = 'o';
        root_names[i][3] = 't';

        for (u32 j = 4; j < 58; ++j) {
            root_names[i][j] = static_cast<char>('a' + (i * 7 + j) % 26);
        }

        root_names[i][58] = static_cast<char>('0' + (i / 10) % 10);
        root_names[i][59] = static_cast<char>('0' + i % 10);
        root_names[i][60] = '\0';
    }

    for (u32 i = 0; i < 20; ++i) {
        char path[128]{};

        std::snprintf(path, sizeof path, "/tmp/ext4/%s", root_names[i]);

        auto entry = astia::fs::open(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

        if (!check_handle(entry, "create root entry") ||
            !check(astia::fs::node_type_sync(path) == astia::fs::directory_reg,
                   "root entry resolves"))
            return 1;

        entry = {};
    }

    bool root_seen[20]{};
    u32  root_entries = 0;

    for (u64 index = 0; index < 256; ++index) {
        char entry_name[256]{};

        astia::fs::file_type entry_type{};

        const long rc = astia::fs::read_directory_sync(
            "/tmp/ext4", index, entry_name, sizeof entry_name, &entry_type, nullptr);

        if (rc == 0)
            break;

        if (!check(rc > 0, "enumerate grown root"))
            return 1;

        ++root_entries;

        for (u32 i = 0; i < 20; ++i) {
            if (std::strcmp(entry_name, root_names[i]) == 0)
                root_seen[i] = true;
        }
    }

    if (!check(root_entries >= 20, "grown root has entries"))
        return 1;

    for (u32 i = 0; i < 20; ++i) {
        if (!check(root_seen[i], "grown root entry visible"))
            return 1;
    }

    for (u32 i = 0; i < 20; ++i) {
        char path[128]{};

        std::snprintf(path, sizeof path, "/tmp/ext4/%s", root_names[i]);

        if (!check(astia::fs::remove_path_sync(path, false) == 0, "unlink root entry"))
            return 1;
    }

    u8 victim_data[4096];

    for (u32 i = 0; i < sizeof victim_data; ++i) {
        victim_data[i] = pattern_byte(i);
    }

    auto victim =
        astia::fs::open("/tmp/ext4/victim", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    if (!check_handle(victim, "create victim") ||
        !check(victim->write(victim_data, sizeof victim_data) ==
                   static_cast<long>(sizeof victim_data),
               "write victim data"))
        return 1;

    if (!check(astia::fs::remove_path_sync("/tmp/ext4/victim", false) == 0,
               "unlink open victim") ||
        !check(astia::fs::node_type_sync("/tmp/ext4/victim") ==
                   astia::fs::directory_unknown,
               "victim name is gone"))
        return 1;

    u8 victim_read[4096]{};

    if (!check(victim->read(victim_read, sizeof victim_read, 0) ==
                   static_cast<long>(sizeof victim_read),
               "read unlinked open victim") ||
        !check(std::memcmp(victim_read, victim_data, sizeof victim_data) == 0,
               "unlinked victim data matches") ||
        !check(victim->size() == static_cast<long>(sizeof victim_data),
               "unlinked victim size"))
        return 1;

    victim = {};

    u32 root_links_before = 0;

    {
        auto root_handle = astia::fs::open_directory("/tmp/ext4");

        if (!check_handle(root_handle, "open root for link count") ||
            !check(root_handle->parent() && root_handle->parent()->nlink() != 0,
                   "root link count readable"))
            return 1;

        root_links_before = root_handle->parent()->nlink();
    }

    if (!check(astia::fs::make_directory_sync("/tmp/ext4/ren1", directory_attributes()) ==
                   0,
               "mkdir ren1"))
        return 1;

    u32 root_links_mkdir = 0;

    {
        auto root_handle = astia::fs::open_directory("/tmp/ext4");

        if (!check_handle(root_handle, "reopen root after mkdir") ||
            !check(root_handle->parent() && root_handle->parent()->nlink() != 0,
                   "root link count readable after mkdir"))
            return 1;

        root_links_mkdir = root_handle->parent()->nlink();
    }

    if (!check(root_links_mkdir == root_links_before + 1, "mkdir adds one root link") ||
        !check(astia::fs::rename_path_sync("/tmp/ext4/ren1", "/tmp/ext4/ren2") == 0,
               "rename ren1 to ren2") ||
        !check(astia::fs::rename_path_sync("/tmp/ext4/ren2", "/tmp/ext4/ren3") == 0,
               "rename ren2 to ren3"))
        return 1;

    u32 root_links_after = 0;

    {
        auto root_handle = astia::fs::open_directory("/tmp/ext4");

        if (!check_handle(root_handle, "reopen root for link count") ||
            !check(root_handle->parent() && root_handle->parent()->nlink() != 0,
                   "root link count readable after rename"))
            return 1;

        root_links_after = root_handle->parent()->nlink();
    }

    if (!check(root_links_after == root_links_mkdir,
               "same-parent rename keeps root link count") ||
        !check(astia::fs::node_type_sync("/tmp/ext4/ren3") == astia::fs::directory_dir,
               "ren3 is a directory") ||
        !check(astia::fs::remove_path_sync("/tmp/ext4/ren3", true) == 0, "rmdir ren3"))
        return 1;

    if (!check(astia::fs::make_directory_sync("/tmp/ext4/result",
                                              directory_attributes()) == 0,
               "mkdir result"))
        return 1;

    auto persisted = astia::fs::open("/tmp/ext4/result/persisted.txt",
                                     ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY);

    const char* persisted_text = "persisted through ext4 module\n";

    const u32 persisted_length = static_cast<u32>(std::strlen(persisted_text));

    if (!check_handle(persisted, "create persisted.txt") ||
        !check(persisted.get() != nullptr &&
                   persisted->write(persisted_text, persisted_length) ==
                       static_cast<long>(persisted_length),
               "write persisted.txt"))
        return 1;

    persisted = {};

    if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount ext4") ||
        !check(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0,
               "remount ext4"))
        return 1;

    auto verify = astia::fs::open("/tmp/ext4/result/persisted.txt", ASTIA_AIO_O_RDONLY);

    char persisted_read[64]{};

    if (!check_handle(verify, "reopen persisted.txt") ||
        !check(verify.get() != nullptr &&
                   verify->read(persisted_read, sizeof persisted_read) ==
                       static_cast<long>(persisted_length),
               "read persisted.txt") ||
        !check(std::strcmp(persisted_read, persisted_text) == 0, "persisted.txt content"))
        return 1;

    verify = {};

    if (!check(astia::fs::make_directory_sync("/tmp/ext4/times",
                                              directory_attributes()) == 0,
               "mkdir times"))
        return 1;

    astia::fs::file_timestamps times{};

    times.atime_sec  = 1700000001;
    times.atime_nsec = 123456789;
    times.mtime_sec  = 1700000002;
    times.mtime_nsec = 987654321;
    times.ctime_sec  = 1700000003;
    times.ctime_nsec = 500000000;

    if (!check(astia::fs::touch_path_sync("/tmp/ext4/times", times, true) == 0,
               "touch times"))
        return 1;

    const astia::fs::file_timestamps recorded =
        astia::fs::node_timestamps("/tmp/ext4/times");

    if (!check(recorded.atime_sec == times.atime_sec &&
                   recorded.atime_nsec == times.atime_nsec &&
                   recorded.mtime_sec == times.mtime_sec &&
                   recorded.mtime_nsec == times.mtime_nsec &&
                   recorded.ctime_sec == times.ctime_sec &&
                   recorded.ctime_nsec == times.ctime_nsec,
               "times round-trip seconds and nanoseconds"))
        return 1;

    auto times_handle = astia::fs::open("/tmp/ext4/times", ASTIA_AIO_O_RDONLY);

    if (!check_handle(times_handle, "open times") ||
        !check(times_handle.get() != nullptr && times_handle->parent().get() != nullptr,
               "times handle has parent"))
        return 1;

    const astia::fs::file_timestamps via_handle = times_handle->timestamps();
    const astia::fs::file_timestamps via_parent = times_handle->parent()->timestamps();

    if (!check(via_handle.atime_sec == times.atime_sec &&
                   via_handle.atime_nsec == times.atime_nsec &&
                   via_handle.mtime_sec == times.mtime_sec &&
                   via_handle.mtime_nsec == times.mtime_nsec &&
                   via_handle.ctime_sec == times.ctime_sec &&
                   via_handle.ctime_nsec == times.ctime_nsec,
               "file timestamps match touch") ||
        !check(via_parent.atime_sec == times.atime_sec &&
                   via_parent.atime_nsec == times.atime_nsec &&
                   via_parent.mtime_sec == times.mtime_sec &&
                   via_parent.mtime_nsec == times.mtime_nsec &&
                   via_parent.ctime_sec == times.ctime_sec &&
                   via_parent.ctime_nsec == times.ctime_nsec,
               "parent timestamps match touch") ||
        !check(times_handle->mtime_sec() == times.mtime_sec &&
                   times_handle->mtime_nsec() == times.mtime_nsec,
               "file mtime accessors match touch"))
        return 1;

    times_handle = {};

    struct time_case {
        u64 seconds;
        u32 nanoseconds;
    };

    const time_case time_cases[] = {
        {static_cast<u64>(static_cast<i64>(-1)), 111111111},
        {static_cast<u64>(static_cast<i64>(-2208988800)), 222222222},
        {2147483648ull, 333333333},
        {2208988800ull, 444444444},
        {8589934592ull, 555555555},
    };

    for (const time_case& value : time_cases) {
        astia::fs::file_timestamps edge = times;

        edge.atime_sec  = value.seconds;
        edge.atime_nsec = value.nanoseconds;
        edge.mtime_sec  = value.seconds;
        edge.mtime_nsec = value.nanoseconds + 1;
        edge.ctime_sec  = value.seconds;
        edge.ctime_nsec = value.nanoseconds + 2;

        const u64 expected = ext4_round_trip_seconds(value.seconds);

        if (!check(astia::fs::touch_path_sync("/tmp/ext4/times", edge, true) == 0,
                   "touch edge times"))
            return 1;

        const astia::fs::file_timestamps edge_recorded =
            astia::fs::node_timestamps("/tmp/ext4/times");

        if (!check(edge_recorded.atime_sec == expected &&
                       edge_recorded.atime_nsec == edge.atime_nsec &&
                       edge_recorded.mtime_sec == expected &&
                       edge_recorded.mtime_nsec == edge.mtime_nsec &&
                       edge_recorded.ctime_sec == expected &&
                       edge_recorded.ctime_nsec == edge.ctime_nsec,
                   "edge times round-trip seconds and nanoseconds"))
            return 1;

        std::printf("EDGE %llu -> %llu nsec %u OK\n",
                    static_cast<unsigned long long>(value.seconds),
                    static_cast<unsigned long long>(expected),
                    static_cast<unsigned>(value.nanoseconds));
    }

    if (!check(astia::fs::touch_path_sync("/tmp/ext4/times", times, true) == 0,
               "restore times"))
        return 1;

    if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount ext4 again"))
        return 1;

    if (!check(fake_device.store(output), "store output image"))
        return 1;

    if (parking)
        std::printf("PARKED %u\n", parking_events);

    std::printf("OK\n");

    return 0;
}

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
}

namespace astia::module {
    bool make_resident() {
        return true;
    }
} // namespace astia::module
