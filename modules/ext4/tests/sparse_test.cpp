#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
using astia::operator""_mib;

#include "arena.hpp"
#include "devfs.hpp"
#include "di_context.hpp"
#include "ext4.hpp"
#include "space.hpp"
#include <sys/stat.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

alignas(16) unsigned char ext4_sparse_heap_storage[1_mib];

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
    using astia::usz;

    constexpr u32 sector_size          = 512;
    constexpr u32 pattern_size         = 4096;
    constexpr u32 mount_payload_size   = 8192;
    constexpr u64 block_number_limit   = 0xFFFFFFFFull;
    constexpr u64 first_out_of_range   = 0x100000000ull;
    constexpr u32 inode_probe_capacity = 33;

    int image_fd    = -1;
    u64 image_bytes = 0;

    u8 pattern_bytes[pattern_size];
    u8 readback_bytes[pattern_size];
    u8 mount_payload[mount_payload_size];
    u8 mount_readback[mount_payload_size];

    u8 pattern_byte(usz index) {
        return static_cast<u8>((index * 37u + 11u) & 0xFFu);
    }

    bool check(bool condition, const char* description) {
        if (!condition)
            std::printf("FAIL: %s\n", description);

        return condition;
    }

    bool read_exact(void* buffer, u32 length, u64 offset) {
        auto* output = static_cast<u8*>(buffer);

        u32 done = 0;

        while (done < length) {
            const long got = pread(image_fd, output + done, length - done,
                                   static_cast<off_t>(offset + done));
            if (got <= 0)
                return false;

            done += static_cast<u32>(got);
        }

        return true;
    }

    bool write_exact(const void* buffer, u32 length, u64 offset) {
        const auto* input = static_cast<const u8*>(buffer);

        u32 done = 0;

        while (done < length) {
            const long put = pwrite(image_fd, input + done, length - done,
                                    static_cast<off_t>(offset + done));
            if (put <= 0)
                return false;

            done += static_cast<u32>(put);
        }

        return true;
    }

    astia::core::task<astia::i64> image_read(void*, void* buffer, u32 length, u64 offset,
                                             astia::core::cltoken) {
        co_return read_exact(buffer, length, offset) ? static_cast<astia::i64>(length)
                                                     : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> image_write(void*, const void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        co_return write_exact(buffer, length, offset) ? static_cast<astia::i64>(length)
                                                      : static_cast<astia::i64>(-EIO);
    }

    class image_blkdev final : public astia::dev::blk::blkdev {
        public:
        image_blkdev() : blkdev("fake-ext4", 0, sector_size) {}

        long ioctl(u64 request, void* argp, usz size) override {
            if (request == astia::dev::blk::ioctl_blk_max_transfer) {
                if (argp == nullptr || size != sizeof(u32))
                    return -EINVAL;

                *static_cast<u32*>(argp) = 64 * 1024;

                return 0;
            }

            return -ENOTTY;
        }

        u64 size() const {
            return image_bytes;
        }

        protected:
        long read_blocks(void* buffer, u32 length, u64 offset) override {
            return read_exact(buffer, length, offset) ? static_cast<long>(length) : -1;
        }

        long write_blocks(const void* buffer, u32 length, u64 offset) override {
            return write_exact(buffer, length, offset) ? static_cast<long>(length) : -1;
        }
    };

    image_blkdev                        fake_device;
    astia::dev::device_file             fake_file(&fake_device);
    astia::fs::filesystems::devfs       devfs_type;
    astia::fs::filesystems::devfs_mount devfs_mount;
    astia::fs::device_node_handle       fake_handle{};

    bool open_volume(astia::ext4::volume& v, bool writable) {
        astia::ext4::device_io io{image_read, image_write, nullptr,
                                  nullptr,    image_bytes, sector_size};

        return v.open(io, writable);
    }

    bool no_mapping(u64, u64) {
        return true;
    }

    bool fixed_clock(u64& sec, u64& nsec) {
        sec  = 1700000000;
        nsec = 0;

        return true;
    }

    bool initialize_runtime() {
        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(ext4_sparse_heap_storage,
                                   sizeof ext4_sparse_heap_storage, no_mapping);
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

        fake_device.configure_geometry(image_bytes, sector_size);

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

        return check(astia::fs::mount_type("ext4", "/tmp/ext4", "/dev/fake-ext4") == 0,
                     "mount ext4") &&
               check(!astia::fs::read_only_path("/tmp/ext4"), "mount is writable");
    }

    bool data_round_trip(astia::ext4::volume& v, u64 block) {
        const u64 offset = block * v.block_size();

        if (!check(v.write_bytes(offset, pattern_bytes, sizeof pattern_bytes),
                   "write high block pattern"))
            return false;

        for (u32 index = 0; index < sizeof readback_bytes; ++index) {
            readback_bytes[index] = 0;
        }

        if (!check(v.read_bytes(offset, readback_bytes, sizeof readback_bytes),
                   "read high block pattern"))
            return false;

        return check(std::memcmp(readback_bytes, pattern_bytes, sizeof pattern_bytes) ==
                         0,
                     "high block pattern matches");
    }

    bool allocate_group_block(astia::ext4::space& space, astia::ext4::volume& v,
                              u32 group, const char* label, u64& block) {
        const u64 expected_base = static_cast<u64>(v.first_data_block()) +
                                  static_cast<u64>(group) * v.blocks_per_group();

        block = 0;

        if (!check(space.alloc_block_in_group(group, block), label))
            return false;

        if (!check(block >= expected_base, "allocated block belongs to group") ||
            !check(block < expected_base + v.blocks_per_group(),
                   "allocated block inside group span"))
            return false;

        std::printf("%s: group %u block %llu (high32 0x%08llx)\n", label, group,
                    static_cast<unsigned long long>(block),
                    static_cast<unsigned long long>(block >> 32));

        return true;
    }

    int run_geometry() {
        astia::ext4::volume v;

        if (!check(open_volume(v, true), "open volume read-write"))
            return 1;

        const u64 blocks = v.blocks_count();
        const u64 first  = v.first_data_block();
        const u64 per    = v.blocks_per_group();
        const u64 groups = (blocks - first + per - 1) / per;

        std::printf("geometry: blocks=%llu groups=%llu blocks_per_group=%llu "
                    "block_size=%u free_blocks=%llu\n",
                    static_cast<unsigned long long>(blocks),
                    static_cast<unsigned long long>(groups),
                    static_cast<unsigned long long>(per), v.block_size(),
                    static_cast<unsigned long long>(v.sb().free_blocks_count()));

        if (!check(blocks > block_number_limit, "blocks_count > 2^32") ||
            !check(v.sb().free_blocks_count() > block_number_limit,
                   "free_blocks_count > 2^32") ||
            !check(v.group_count() == groups, "group_count matches geometry") ||
            !check((v.feature_incompat() & astia::ext4::incompat_64bit) != 0,
                   "64bit feature present") ||
            !check(v.has_extents_feature(), "extents feature present"))
            return 1;

        astia::ext4::space space(v);

        const u32 last = v.group_count() - 1;

        astia::ext4::group_descriptor descriptor;

        if (!check(v.read_group(last, descriptor), "read last group") ||
            !check((descriptor.flags() & astia::ext4::group_flag_block_uninit) == 0,
                   "last group block bitmap initialised by mke2fs"))
            return 1;

        std::printf("last group %u: block_uninit=0 inode_uninit=%u\n", last,
                    static_cast<unsigned>((descriptor.flags() &
                                           astia::ext4::group_flag_inode_uninit) != 0));

        u64 high_block = 0;

        if (!check(allocate_group_block(space, v, last, "last-group alloc", high_block),
                   "allocate last group") ||
            !check(high_block >= first_out_of_range,
                   "last-group block number exceeds 2^32"))
            return 1;

        if (!data_round_trip(v, high_block))
            return 1;

        astia::ext4::group_descriptor after;

        if (!check(v.read_group(last, after), "re-read last group"))
            return 1;

        std::printf("last group %u after alloc: block_uninit=%u "
                    "free_blocks=%u\n",
                    last,
                    static_cast<unsigned>(
                        (after.flags() & astia::ext4::group_flag_block_uninit) != 0),
                    after.free_blocks_count());

        if (!check(space.free_block(high_block), "free last-group block"))
            return 1;

        u32  uninit_group = 0;
        bool found_uninit = false;

        for (u32 group = v.group_count(); group != 0; --group) {
            astia::ext4::group_descriptor probe;

            if (!check(v.read_group(group - 1, probe), "scan group descriptor"))
                return 1;

            if ((probe.flags() & astia::ext4::group_flag_block_uninit) != 0) {
                uninit_group = group - 1;
                found_uninit = true;

                break;
            }
        }

        if (!check(found_uninit, "found a BLOCK_UNINIT group"))
            return 1;

        astia::ext4::group_descriptor lazy;

        if (!check(v.read_group(uninit_group, lazy), "read uninit group") ||
            !check((lazy.flags() & astia::ext4::group_flag_block_uninit) != 0,
                   "group starts block-uninit"))
            return 1;

        const u32 lazy_free_before = lazy.free_blocks_count();
        const u64 lazy_base        = first + static_cast<u64>(uninit_group) * per;

        std::printf("uninit group %u: block_uninit=1 free_blocks=%u base=%llu\n",
                    uninit_group, lazy_free_before,
                    static_cast<unsigned long long>(lazy_base));

        u64 lazy_block = 0;

        if (!check(allocate_group_block(space, v, uninit_group, "uninit-group alloc",
                                        lazy_block),
                   "allocate in uninit group"))
            return 1;

        astia::ext4::group_descriptor initialised;

        if (!check(v.read_group(uninit_group, initialised),
                   "re-read initialised group") ||
            !check((initialised.flags() & astia::ext4::group_flag_block_uninit) == 0,
                   "block_uninit cleared after allocation"))
            return 1;

        std::printf("uninit group %u after alloc: block_uninit=0 "
                    "free_blocks=%u (delta %d)\n",
                    uninit_group, initialised.free_blocks_count(),
                    static_cast<int>(initialised.free_blocks_count()) -
                        static_cast<int>(lazy_free_before));
        std::printf("uninit group block %llu (high32 0x%08llx)\n",
                    static_cast<unsigned long long>(lazy_block),
                    static_cast<unsigned long long>(lazy_block >> 32));

        if (!check(lazy_block >= first_out_of_range,
                   "uninit-group block number exceeds 2^32") ||
            !data_round_trip(v, lazy_block) ||
            !check(space.free_block(lazy_block), "free uninit-group block"))
            return 1;

        astia::ext4::group_descriptor restored;

        if (!check(v.read_group(uninit_group, restored), "re-read group after free") ||
            !check(restored.free_blocks_count() == lazy_free_before,
                   "uninit-group free count restored"))
            return 1;

        u64 low_block = 0;

        if (!check(allocate_group_block(space, v, 0, "group-0 alloc", low_block),
                   "allocate group 0") ||
            !data_round_trip(v, low_block) ||
            !check(space.free_block(low_block), "free group-0 block"))
            return 1;

        astia::ext4::inode_record probes[inode_probe_capacity];

        u32 probe_count = 0;

        if (!check(v.read_group(0, descriptor), "read group 0 descriptor"))
            return 1;

        const u32 group0_free = descriptor.free_inodes_count();

        if (group0_free < inode_probe_capacity - 1) {
            const u32 wanted = group0_free + 1;

            std::printf("inode probe: group 0 has %u free inodes; allocating %u\n",
                        group0_free, wanted);

            for (; probe_count < wanted; ++probe_count) {
                if (!check(space.alloc_inode(astia::ext4::node_type_sync::regular,
                                             probes[probe_count]),
                           "allocate probe inode"))
                    return 1;

                std::printf("inode probe: allocated inode %u\n",
                            probes[probe_count].number);
            }

            astia::ext4::group_descriptor inode_group;

            if (!check(v.read_group(1, inode_group), "read group 1") ||
                !check((inode_group.flags() & astia::ext4::group_flag_inode_uninit) == 0,
                       "inode_uninit cleared by allocation") ||
                !check((inode_group.flags() & astia::ext4::group_flag_inode_zeroed) != 0,
                       "inode table marked zeroed"))
                return 1;

            std::printf("inode group 1 after alloc: inode_uninit=0 "
                        "inode_zeroed=1 free_inodes=%u\n",
                        inode_group.free_inodes_count());

            while (probe_count != 0) {
                --probe_count;

                if (!check(space.free_inode(probes[probe_count]), "free probe inode"))
                    return 1;
            }
        }
        else {
            std::printf("inode probe: group 0 has %u free inodes; skipped\n",
                        group0_free);
        }

        if (!check(v.sync(), "sync volume"))
            return 1;

        return 0;
    }

    int run_mount() {
        if (!initialize_runtime())
            return 1;

        for (u32 index = 0; index < sizeof mount_payload; ++index) {
            mount_payload[index] = pattern_byte(index);
        }

        if (!check(astia::fs::make_directory_sync("/tmp/ext4/bigdir",
                                                  directory_attributes()) == 0,
                   "mkdir /bigdir"))
            return 1;

        auto writer = astia::fs::open("/tmp/ext4/bigdir/large.txt",
                                      ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

        if (!check(writer.get() != nullptr, "create /bigdir/large.txt") ||
            !check(writer->write(mount_payload, sizeof mount_payload) ==
                       static_cast<long>(sizeof mount_payload),
                   "write large.txt"))
            return 1;

        writer = {};

        auto reader = astia::fs::open("/tmp/ext4/bigdir/large.txt", ASTIA_AIO_O_RDONLY);

        if (!check(reader.get() != nullptr, "reopen large.txt") ||
            !check(reader->read(mount_readback, sizeof mount_readback, 0) ==
                       static_cast<long>(sizeof mount_readback),
                   "read large.txt") ||
            !check(std::memcmp(mount_readback, mount_payload, sizeof mount_payload) == 0,
                   "large.txt content matches"))
            return 1;

        reader = {};

        if (!check(astia::fs::unmount_type("/tmp/ext4") == 0, "unmount ext4"))
            return 1;

        return 0;
    }
} // namespace

int main(int argc, char** argv) {
    astia_test::install_di_context();

    const char* image = argc > 1 ? argv[1] : nullptr;
    const char* mode  = argc > 2 ? argv[2] : nullptr;

    if (image == nullptr || mode == nullptr) {
        std::printf("usage: %s IMAGE geometry|mount\n", argv[0]);

        return 2;
    }

    image_fd = open(image, O_RDWR);
    if (image_fd < 0) {
        std::printf("FAIL: open image: %s\n", std::strerror(errno));

        return 1;
    }

    struct stat info {};

    if (fstat(image_fd, &info) != 0 || info.st_size <= 0) {
        std::printf("FAIL: fstat image\n");

        return 1;
    }

    image_bytes = static_cast<u64>(info.st_size);

    for (u32 index = 0; index < sizeof pattern_bytes; ++index) {
        pattern_bytes[index] = pattern_byte(index);
    }

    const bool geometry = std::strcmp(mode, "geometry") == 0;

    if (!geometry && std::strcmp(mode, "mount") != 0) {
        std::printf("FAIL: unknown mode %s\n", mode);

        return 2;
    }

    const int result = geometry ? run_geometry() : run_mount();
    if (result != 0)
        return result;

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
