#include "disk.hpp"
#include "indirect.hpp"
#include "space.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace astia::fs {
    bool realtime_now(u64& sec, u64& nsec) {
        sec  = 1700000300;
        nsec = 0;

        return true;
    }
} // namespace astia::fs

namespace {
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using astia::ext4::load16;
    using astia::ext4::load32;

    struct host_device {
        std::FILE* file              = nullptr;
        u64        size              = 0;
        u32        successful_writes = 0;
        u32        fail_after        = 0;
        bool       fail_writes       = false;
        u32        reads             = 0;
        u32        writes            = 0;
        u32        max_read          = 0;
        u32        max_write         = 0;
    };

    void arm_write_failures(host_device& device, u32 remaining) {
        device.fail_writes = true;
        device.fail_after  = device.successful_writes + remaining;
    }

    bool host_read(host_device& device, u64 offset, void* buffer, usz length) {
        if (device.file == nullptr || offset > device.size ||
            length > device.size - offset)
            return false;

        if (std::fseek(device.file, static_cast<long>(offset), SEEK_SET) != 0)
            return false;

        if (length == 0)
            return true;

        return std::fread(buffer, 1, length, device.file) == length;
    }

    bool host_write(host_device& device, u64 offset, const void* buffer, usz length) {
        if (device.file == nullptr || offset > device.size ||
            length > device.size - offset)
            return false;

        if (std::fseek(device.file, static_cast<long>(offset), SEEK_SET) != 0)
            return false;

        if (length == 0)
            return true;

        if (std::fwrite(buffer, 1, length, device.file) != length)
            return false;

        return std::fflush(device.file) == 0;
    }

    astia::core::task<astia::i64> device_read(void* context, void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        auto& device = *static_cast<host_device*>(context);

        ++device.reads;

        if (length > device.max_read)
            device.max_read = length;

        co_return host_read(device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> device_write(void* context, const void* buffer,
                                               u32 length, u64 offset,
                                               astia::core::cltoken) {
        auto& device = *static_cast<host_device*>(context);

        ++device.writes;

        if (length > device.max_write)
            device.max_write = length;

        if (device.fail_writes && device.successful_writes >= device.fail_after)
            co_return static_cast<astia::i64>(-EIO);

        if (!host_write(device, offset, buffer, length))
            co_return static_cast<astia::i64>(-EIO);

        ++device.successful_writes;

        co_return static_cast<astia::i64>(length);
    }

    struct parking_context {
        host_device*            device = nullptr;
        std::coroutine_handle<> parked{};
        u32                     resumes = 0;
    };

    struct parking_suspend {
        parking_context* context;

        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<> handle) const noexcept {
            context->parked = handle;
        }

        void await_resume() const noexcept {}
    };

    astia::core::task<astia::i64> parking_read(void* context, void* buffer, u32 length,
                                               u64 offset, astia::core::cltoken) {
        auto& parking = *static_cast<parking_context*>(context);

        co_await parking_suspend{&parking};

        co_return host_read(*parking.device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    void parking_service(void* context) {
        auto& parking = *static_cast<parking_context*>(context);

        if (!parking.parked)
            return;

        auto handle = parking.parked;

        parking.parked = {};

        ++parking.resumes;

        handle.resume();
    }

    struct staged_parking_context {
        host_device*            device = nullptr;
        std::coroutine_handle<> parked{};
        u32                     services = 0;
        u32                     attempts = 0;
    };

    struct staged_parking_suspend {
        staged_parking_context* context;

        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<> handle) const noexcept {
            context->parked   = handle;
            context->attempts = 0;
        }

        void await_resume() const noexcept {}
    };

    astia::core::task<astia::i64> staged_parking_read(void* context, void* buffer,
                                                      u32 length, u64 offset,
                                                      astia::core::cltoken) {
        auto& staged = *static_cast<staged_parking_context*>(context);

        co_await staged_parking_suspend{&staged};

        co_return host_read(*staged.device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    void staged_parking_service(void* context) {
        auto& staged = *static_cast<staged_parking_context*>(context);

        ++staged.services;

        if (!staged.parked || ++staged.attempts < 2)
            return;

        auto handle = staged.parked;

        staged.parked = {};

        handle.resume();
    }

    bool check(bool condition, const char* description) {
        if (!condition)
            std::printf("FAIL: %s\n", description);

        return condition;
    }

    u8 text_length(const char* text) {
        u8 length = 0;

        while (text[length] != '\0') {
            ++length;
        }

        return length;
    }

    bool name_matches(const u8* name, u8 length, const char* wanted, u8 wanted_length) {
        if (length != wanted_length)
            return false;

        for (u8 i = 0; i < length; ++i) {
            if (name[i] != static_cast<u8>(wanted[i]))
                return false;
        }

        return true;
    }

    bool map_logical(astia::ext4::volume& volume, const astia::ext4::inode_record& node,
                     u32 logical, u64& physical) {
        if ((node.flags() & astia::ext4::inode_extents) != 0) {
            const u8* root = node.block_area();

            if (load16(root) != astia::ext4::extent_magic)
                return false;

            const u16 entries = load16(root + 2);
            const u16 depth   = load16(root + 6);

            if (depth != 0 || entries > 4)
                return false;

            for (u16 i = 0; i < entries; ++i) {
                const u8* extent = root + 12 + static_cast<u32>(i) * 12;

                const u32 first   = load32(extent);
                const u16 encoded = load16(extent + 4);
                const u32 length =
                    encoded > 32768 ? static_cast<u32>(encoded - 32768) : encoded;
                const u64 start =
                    static_cast<u64>(load16(extent + 6)) << 32 | load32(extent + 8);

                if (length == 0 || logical < first || logical - first >= length)
                    continue;

                if (encoded > 32768) {
                    physical = 0;

                    return true;
                }

                physical = start + (logical - first);

                return physical < volume.blocks_count();
            }

            physical = 0;

            return true;
        }

        if (logical >= 12)
            return false;

        physical = node.logical_block_at(logical);

        return physical == 0 || physical < volume.blocks_count();
    }

    bool find_entry(astia::ext4::volume&             volume,
                    const astia::ext4::inode_record& directory, const char* wanted,
                    u32& inode) {
        if (!directory.is_directory())
            return false;

        const u32 block_size = volume.block_size();
        const u64 size       = directory.size();

        if (size == 0 || block_size > 4096)
            return false;

        const u64 block_count = (size + block_size - 1) / block_size;
        if (block_count > 1024)
            return false;

        const u8 wanted_length = text_length(wanted);

        u8 block[4096];

        for (u64 logical = 0; logical < block_count; ++logical) {
            u64 physical = 0;

            if (!map_logical(volume, directory, static_cast<u32>(logical), physical))
                return false;

            if (physical == 0)
                continue;

            if (!volume.read_block(physical, block))
                return false;

            u32 offset = 0;

            while (offset + 8 <= block_size) {
                const u32 entry_inode   = load32(block + offset);
                const u16 record_length = load16(block + offset + 4);
                const u8  name_length   = block[offset + 6];

                if (record_length < 8 || (record_length & 3) != 0 ||
                    record_length > block_size - offset ||
                    name_length > record_length - 8)
                    return false;

                if (entry_inode == 0 && name_length == 0 && block[offset + 7] == 0xDE)
                    break;

                if (entry_inode != 0 && name_matches(block + offset + 8, name_length,
                                                     wanted, wanted_length)) {
                    inode = entry_inode;

                    return true;
                }

                offset += record_length;
            }
        }

        return false;
    }

    bool reopen(host_device& device, const char* path, u64& size) {
        if (device.file != nullptr)
            std::fclose(device.file);

        device.file = std::fopen(path, "rb");

        if (device.file == nullptr)
            return false;

        if (std::fseek(device.file, 0, SEEK_END) != 0)
            return false;

        const long end = std::ftell(device.file);
        if (end < 0)
            return false;

        size        = static_cast<u64>(end);
        device.size = size;

        return true;
    }

    int run_space_mode(astia::ext4::volume& volume) {
        using astia::ext4::group_descriptor;
        using astia::ext4::inode_record;
        using astia::ext4::node_type_sync;
        using astia::ext4::space;

        space allocator(volume);

        const u32 group_count = volume.group_count();
        const u32 total_free  = volume.sb().free_inodes_count();

        std::vector<u32>          group_baseline;
        std::vector<inode_record> allocated;

        group_baseline.reserve(group_count);

        for (u32 group = 0; group < group_count; ++group) {
            group_descriptor descriptor;

            if (!check(volume.read_group(group, descriptor), "read inode group baseline"))
                return 1;

            group_baseline.push_back(descriptor.free_inodes_count());
        }

        allocated.reserve(total_free);

        inode_record node;

        while (allocator.alloc_inode(node_type_sync::regular, node)) {
            allocated.push_back(node);

            if (allocated.size() > total_free) {
                std::printf("FAIL: allocated more inodes than were free\n");

                return 1;
            }
        }

        if (!check(allocated.size() == total_free, "allocated every free inode") ||
            !check(volume.sb().free_inodes_count() == 0,
                   "superblock free inode count reached zero"))
            return 1;

        for (u32 group = 0; group < group_count; ++group) {
            group_descriptor descriptor;

            if (!check(volume.read_group(group, descriptor),
                       "read exhausted inode group") ||
                !check(descriptor.free_inodes_count() == 0,
                       "group free inode count reached zero"))
                return 1;
        }

        std::fprintf(stderr, "inode counters: allocated %zu inodes across %u groups\n",
                     allocated.size(), group_count);

        for (inode_record& value : allocated) {
            if (!check(allocator.free_inode(value), "free allocated inode"))
                return 1;
        }

        allocated.clear();

        if (!check(volume.sb().free_inodes_count() == total_free,
                   "superblock free inode count restored"))
            return 1;

        for (u32 group = 0; group < group_count; ++group) {
            group_descriptor descriptor;

            if (!check(volume.read_group(group, descriptor),
                       "read restored inode group") ||
                !check(descriptor.free_inodes_count() == group_baseline[group],
                       "group free inode count restored"))
                return 1;
        }

        group_descriptor group0;

        if (!check(volume.read_group(0, group0), "read group 0"))
            return 1;

        u8 block_bitmap[4096];
        u8 inode_bitmap[4096];

        if (!check(volume.read_block(group0.block_bitmap(), block_bitmap),
                   "read block bitmap") ||
            !check(volume.read_block(group0.inode_bitmap(), inode_bitmap),
                   "read inode bitmap"))
            return 1;

        const u8 block_saved = block_bitmap[0];
        const u8 inode_saved = inode_bitmap[0];

        block_bitmap[0] = static_cast<u8>(block_bitmap[0] ^ 0xFF);

        if (!check(volume.write_block(group0.block_bitmap(), block_bitmap),
                   "corrupt block bitmap"))
            return 1;

        const u64  blocks_before   = volume.sb().free_blocks_count();
        const u32  group_before    = group0.free_blocks_count();
        u64        allocated_block = 0;
        const bool block_refused   = !allocator.alloc_block_in_group(0, allocated_block);

        if (!check(block_refused, "block allocation refused a bad bitmap") ||
            !check(volume.sb().free_blocks_count() == blocks_before,
                   "bad block bitmap left the superblock free count alone"))
            return 1;

        if (!check(volume.read_group(0, group0), "re-read group after refusal") ||
            !check(group0.free_blocks_count() == group_before,
                   "bad block bitmap left the group free count alone") ||
            !check(volume.read_inode(2, node),
                   "volume still readable after refused allocation"))
            return 1;

        block_bitmap[0] = block_saved;

        if (!check(volume.write_block(group0.block_bitmap(), block_bitmap),
                   "restore block bitmap") ||
            !check(allocator.alloc_block_in_group(0, allocated_block),
                   "block allocation works after restore") ||
            !check(allocator.free_block(allocated_block), "restored block can be freed"))
            return 1;

        inode_bitmap[0] = static_cast<u8>(inode_bitmap[0] ^ 0xFF);

        if (!check(volume.write_block(group0.inode_bitmap(), inode_bitmap),
                   "corrupt inode bitmap"))
            return 1;

        const u32 inodes_before = volume.sb().free_inodes_count();

        inode_record fresh;

        // A fresh allocator starts its rotor at group 0, where the corrupted
        // bitmap is, so the refusal is what this checks - not where the
        // long-lived allocator happens to point after the churn above.
        space      fresh_allocator(volume);

        const bool inode_refused =
            !fresh_allocator.alloc_inode(node_type_sync::regular, fresh);

        if (!check(inode_refused, "inode allocation refused a bad bitmap") ||
            !check(volume.sb().free_inodes_count() == inodes_before,
                   "bad inode bitmap left the superblock free count alone"))
            return 1;

        inode_bitmap[0] = inode_saved;

        if (!check(volume.write_block(group0.inode_bitmap(), inode_bitmap),
                   "restore inode bitmap") ||
            !check(allocator.alloc_inode(node_type_sync::regular, fresh),
                   "inode allocation works after restore") ||
            !check(allocator.free_inode(fresh), "restored inode can be freed"))
            return 1;

        std::fprintf(stderr, "bitmap checksums: block refusal=%d inode refusal=%d\n",
                     block_refused ? 1 : 0, inode_refused ? 1 : 0);

        auto refuses_metadata = [&](u64 target) -> bool {
            u8 before[4096];
            u8 after[4096];

            if (!volume.read_block(group0.block_bitmap(), before))
                return false;

            const bool freed = allocator.free_block(target);

            if (!volume.read_block(group0.block_bitmap(), after))
                return false;

            const bool same = std::memcmp(before, after, volume.block_size()) == 0;

            return !freed && same;
        };

        const u64 base = static_cast<u64>(volume.first_data_block());

        if (!check(refuses_metadata(group0.block_bitmap()),
                   "free refuses the block bitmap") ||
            !check(refuses_metadata(group0.inode_bitmap()),
                   "free refuses the inode bitmap") ||
            !check(refuses_metadata(group0.inode_table()),
                   "free refuses the inode table") ||
            !check(refuses_metadata(base), "free refuses the superblock/GDT blocks"))
            return 1;

        std::fprintf(stderr, "reserved blocks: block bitmap, inode bitmap, inode table "
                             "and superblock/GDT refused\n");

        group_descriptor group1;

        if (volume.group_count() > 1 &&
            check(volume.read_group(1, group1), "read backup group")) {
            u64 group_block = 0;

            if ((group1.flags() & astia::ext4::group_flag_block_uninit) != 0) {
                if (!check(allocator.alloc_block_in_group(1, group_block),
                           "initialise backup group allocation") ||
                    !check(allocator.free_block(group_block),
                           "free an initialised backup-group block"))
                    return 1;
            }

            const u64 backup_base = static_cast<u64>(volume.first_data_block()) +
                                    static_cast<u64>(volume.blocks_per_group());

            if (!check(!allocator.free_block(backup_base),
                       "free refuses the backup superblock/GDT blocks"))
                return 1;

            std::fprintf(stderr, "reserved blocks: backup superblock/GDT refused\n");
        }

        if (!check(allocator.flush(), "flush space mode"))
            return 1;

        return 0;
    }

    int run_requests_mode(astia::ext4::volume& volume, host_device& device) {
        const u32 block_size = volume.block_size();

        std::vector<u8> block(block_size);

        device.reads     = 0;
        device.writes    = 0;
        device.max_read  = 0;
        device.max_write = 0;

        if (!check(volume.read_block(0, block.data()), "read block for request size"))
            return 1;

        if (!check(device.reads == 1, "block read is one device request") ||
            !check(device.max_read == block_size, "block read spans the whole block"))
            return 1;

        device.reads     = 0;
        device.writes    = 0;
        device.max_read  = 0;
        device.max_write = 0;

        if (!check(volume.write_home_block(0, block.data()),
                   "write the block back unchanged"))
            return 1;

        if (!check(device.writes == 1, "block write is one device request") ||
            !check(device.max_write == block_size, "block write spans the whole block"))
            return 1;

        return 0;
    }

    int run_fail_mode(astia::ext4::volume& volume, host_device& device) {
        u8 block[4096];

        if (!check(volume.block_size() <= sizeof block, "block fits fail buffer") ||
            !check(volume.read_block(0, block), "read block before failure"))
            return 1;

        block[0] = static_cast<u8>(block[0] ^ 0xFF);

        if (!check(volume.write_block(0, block), "one successful write"))
            return 1;

        arm_write_failures(device, 0);

        if (!check(!volume.write_block(0, block), "injected write fails") ||
            !check(volume.failed(), "volume failed after device write failure"))
            return 1;

        if (!check(volume.read_block(0, block), "read still succeeds after failure"))
            return 1;

        const u8 data[512]{};

        if (!check(!volume.write_block(0, block), "write_block refused after failure") ||
            !check(!volume.write_bytes(0, data, sizeof data),
                   "write_bytes refused after failure") ||
            !check(!volume.write_data_block(0, block),
                   "write_data_block refused after failure") ||
            !check(!volume.write_home_block(0, block),
                   "write_home_block refused after failure") ||
            !check(!volume.sync(), "sync refused after failure") ||
            !check(!volume.commit(), "commit refused after failure"))
            return 1;

        std::fprintf(stderr, "fail-stop: %u device writes observed\n",
                     device.successful_writes);

        return 0;
    }

    int run_indirect_mode(astia::ext4::volume& volume, host_device& device) {
        using astia::ext4::inode_record;
        using astia::ext4::space;

        inode_record root;

        u32 file_inode = 0;

        if (!check(volume.read_inode(2, root), "read root inode for indirect mode") ||
            !check(find_entry(volume, root, "data.bin", file_inode), "find /data.bin") ||
            !check(file_inode != 0, "locate /data.bin inode"))
            return 1;

        inode_record node;

        if (!check(volume.read_inode(file_inode, node), "read /data.bin inode") ||
            !check(node.is_regular(), "/data.bin is a regular file") ||
            !check((node.flags() & astia::ext4::inode_extents) == 0,
                   "/data.bin uses indirect block pointers"))
            return 1;

        space allocator(volume);

        u64 physical = 0;

        if (!check(astia::ext4::indirect::map_or_alloc(volume, allocator, node, 12,
                                                       physical),
                   "allocate the first single-indirect block") ||
            !check(physical != 0, "indirect data block allocated"))
            return 1;

        // One successful device write per block: the bitmap and the group
        // descriptor are written first, so two more successes let the
        // pointer-block write be the one that fails.
        arm_write_failures(device, 2);

        u64 second = 0;

        if (!check(
                !astia::ext4::indirect::map_or_alloc(volume, allocator, node, 13, second),
                "indirect allocation fails after injection") ||
            !check(volume.failed(), "volume failed during indirect allocation"))
            return 1;

        std::fprintf(stderr, "indirect fail-stop: %u device writes observed\n",
                     device.successful_writes);

        return 0;
    }
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::printf("usage: %s IMAGE [MODE]\n", argv[0]);

        return 2;
    }

    const char* mode = argc > 2 ? argv[2] : nullptr;

    host_device device;

    device.file = std::fopen(argv[1], "r+b");

    if (device.file == nullptr) {
        std::printf("FAIL: open image\n");

        return 1;
    }

    if (std::fseek(device.file, 0, SEEK_END) != 0) {
        std::printf("FAIL: size image\n");

        return 1;
    }

    const long image_end = std::ftell(device.file);
    if (image_end < 0) {
        std::printf("FAIL: size image\n");

        return 1;
    }

    device.size = static_cast<u64>(image_end);

    astia::ext4::device_io io{device_read, device_write, nullptr,
                              &device,     device.size,  512};

    astia::ext4::volume volume;

    if (!check(volume.open(io, true), "open volume for writing"))
        return 1;

    const bool ext4_fixture = mode == nullptr || std::strcmp(mode, "space") == 0 ||
                              std::strcmp(mode, "fail") == 0;
    if (ext4_fixture) {
        if (!check(volume.writable(), "volume is writable") ||
            !check(volume.block_size() == 1024, "block size is 1024") ||
            !check(volume.metadata_csum(), "metadata checksums enabled") ||
            !check(volume.inode_size() == 256, "inode size is 256"))
            return 1;

        if (!check(astia::ext4::group_inode_count(0, 496, 992) == 496,
                   "full inode group count") ||
            !check(astia::ext4::group_inode_count(1, 496, 992) == 496,
                   "second full inode group count") ||
            !check(astia::ext4::group_inode_count(2, 496, 1000) == 8,
                   "partial inode group count") ||
            !check(astia::ext4::group_inode_count(2, 496, 992) == 0,
                   "zero-length inode group count") ||
            !check(astia::ext4::group_inode_count(4, 496, 992) == 0,
                   "group beyond the inode count"))
            return 1;
    }

    if (mode != nullptr) {
        int result = 2;

        if (std::strcmp(mode, "space") == 0)
            result = run_space_mode(volume);
        else if (std::strcmp(mode, "requests") == 0)
            result = run_requests_mode(volume, device);
        else if (std::strcmp(mode, "fail") == 0)
            result = run_fail_mode(volume, device);
        else if (std::strcmp(mode, "indirect") == 0)
            result = run_indirect_mode(volume, device);

        if (result == 2) {
            (void) check(false, "known disk test mode");

            return 2;
        }

        if (result != 0)
            return 1;

        std::fclose(device.file);

        std::printf("OK\n");

        return 0;
    }

    if (!check(volume.sb().verify_checksum(), "superblock checksum") ||
        !check(volume.sb().magic() == astia::ext4::super_magic, "superblock magic"))
        return 1;

    const u64 blocks_count = volume.blocks_count();

    if (!check(volume.write_superblock(), "write superblock") ||
        !check(volume.read_superblock(), "read superblock back") ||
        !check(volume.sb().verify_checksum(), "superblock checksum after round-trip") ||
        !check(volume.blocks_count() == blocks_count, "blocks count preserved"))
        return 1;

    astia::ext4::group_descriptor group;

    if (!check(volume.read_group(0, group), "read group descriptor") ||
        !check(volume.write_group(0, group), "write group descriptor"))
        return 1;

    astia::ext4::inode_record root;
    astia::ext4::inode_record etc;
    astia::ext4::inode_record known;

    if (!check(volume.read_inode(2, root), "read root inode") ||
        !check(root.is_directory(), "root is a directory"))
        return 1;

    u32 etc_inode   = 0;
    u32 known_inode = 0;

    if (!check(find_entry(volume, root, "etc", etc_inode), "find /etc") ||
        !check(volume.read_inode(etc_inode, etc), "read /etc inode") ||
        !check(find_entry(volume, etc, "known.txt", known_inode),
               "find /etc/known.txt") ||
        !check(volume.read_inode(known_inode, known), "read known.txt inode") ||
        !check(known.is_regular(), "known.txt is a regular file") ||
        !check(known.verify_checksum(volume.checksum_seed()), "known.txt inode checksum"))
        return 1;

    const u32 stamp = 1700000123;

    known.set_atime(stamp);
    known.set_ctime(stamp);
    known.set_mtime(stamp);

    if (!check(volume.write_inode(known), "write known.txt inode"))
        return 1;

    astia::ext4::inode_record reloaded;

    if (!check(volume.read_inode(known.number, reloaded), "read written inode") ||
        !check(reloaded.verify_checksum(volume.checksum_seed()),
               "written inode checksum") ||
        !check(reloaded.atime() == stamp, "atime written") ||
        !check(reloaded.ctime() == stamp, "ctime written") ||
        !check(reloaded.mtime() == stamp, "mtime written"))
        return 1;

    const u16 expected_mounts = static_cast<u16>(volume.sb().mnt_count() + 1);

    volume.sb().set_mnt_count(expected_mounts);
    volume.sb().set_state(1);
    volume.mark_superblock_dirty();

    if (!check(volume.sync(), "sync superblock") ||
        !check(!volume.dirty(), "volume is clean"))
        return 1;

    u64 reopen_size = 0;

    if (!check(reopen(device, argv[1], reopen_size), "reopen image"))
        return 1;

    astia::ext4::device_io readonly_io{device_read, nullptr,     nullptr,
                                       &device,     reopen_size, 512};

    astia::ext4::volume readonly;

    if (!check(readonly.open(readonly_io, false), "open volume read-only") ||
        !check(!readonly.writable(), "read-only volume is not writable"))
        return 1;

    astia::ext4::inode_record verified;

    if (!check(readonly.read_inode(known.number, verified), "read inode after reopen") ||
        !check(verified.verify_checksum(readonly.checksum_seed()),
               "inode checksum after reopen") ||
        !check(verified.atime() == stamp, "atime persisted") ||
        !check(verified.ctime() == stamp, "ctime persisted") ||
        !check(verified.mtime() == stamp, "mtime persisted") ||
        !check(readonly.sb().mnt_count() == expected_mounts, "mount count persisted") ||
        !check(readonly.sb().state() == 1, "state persisted") ||
        !check(readonly.sb().verify_checksum(), "superblock checksum persisted"))
        return 1;

    parking_context        park{&device};
    astia::ext4::device_io parking_io{parking_read, device_write, parking_service,
                                      &park,        device.size,  512};

    astia::ext4::volume parked;

    if (!check(parked.open(parking_io, false), "open volume with parking seam"))
        return 1;

    u8 parked_buffer[512]{};

    auto parked_task = parked.read_bytes_async(0, parked_buffer, sizeof parked_buffer);

    if (!check(parked_task.valid(), "parking read task started"))
        return 1;

    parked_task.resume();

    if (!check(!parked_task.done(), "read_bytes_async suspends on parking seam"))
        return 1;

    const u32 resumes_before = park.resumes;

    parking_service(&park);
    parked_task.resume();

    if (!check(park.resumes > resumes_before, "service resumed parked read") ||
        !check(parked_task.done() && !parked_task.failed() &&
                   parked_task.value() != nullptr && *parked_task.value(),
               "read_bytes_async completes once service is driven"))
        return 1;

    staged_parking_context staged{&device};
    astia::ext4::device_io staged_io{
        staged_parking_read, device_write, staged_parking_service, &staged,
        device.size,         512};

    astia::ext4::volume staged_volume;

    if (!check(staged_volume.open(staged_io, false),
               "open volume with two-phase parking seam"))
        return 1;

    u8        staged_buffer[512]{};
    const u32 services_before = staged.services;

    if (!check(staged_volume.read_bytes(0, staged_buffer, sizeof staged_buffer),
               "read survives a device needing two service attempts"))
        return 1;

    if (!check(staged.services - services_before == 2,
               "parked request needed exactly two service attempts"))
        return 1;

    std::fprintf(stderr, "two-phase service attempts: %u\n",
                 staged.services - services_before);

    std::fclose(device.file);

    std::printf("OK\n");

    return 0;
}
