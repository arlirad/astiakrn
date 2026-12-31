#include "dir.hpp"
#include "extent.hpp"
#include "journal.hpp"

#include <cstdio>
#include <cstring>

namespace astia::fs {
    bool realtime_now(u64& sec, u64& nsec) {
        sec  = 1700000200;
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
    using astia::core::be;
    using astia::ext4::device_io;
    using astia::ext4::group_descriptor;
    using astia::ext4::inode_record;
    using astia::ext4::journal;

    constexpr u32  test_block_size = 1024;
    constexpr u32  journal_inode   = 8;
    constexpr u32  target_size     = 128;
    constexpr u32  target_mtime    = 0x5555AAAA;
    constexpr char payload[]       = "journal replay payload\n";

    struct host_device {
        std::FILE* file = nullptr;
        u64        size = 0;
    };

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

        co_return host_read(device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> device_write(void* context, const void* buffer,
                                               u32 length, u64 offset,
                                               astia::core::cltoken) {
        auto& device = *static_cast<host_device*>(context);

        co_return host_write(device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    bool check(bool condition, const char* description) {
        if (!condition)
            std::printf("FAIL: %s\n", description);

        return condition;
    }

    bool copy_bytes_file(const char* input, const char* output) {
        if (std::strcmp(input, output) == 0)
            return true;

        std::FILE* source = std::fopen(input, "rb");
        if (source == nullptr)
            return false;

        std::FILE* destination = std::fopen(output, "wb");
        if (destination == nullptr) {
            std::fclose(source);

            return false;
        }

        u8  buffer[4096];
        usz amount = 0;

        while ((amount = std::fread(buffer, 1, sizeof buffer, source)) != 0) {
            if (std::fwrite(buffer, 1, amount, destination) != amount) {
                std::fclose(source);
                std::fclose(destination);

                return false;
            }
        }

        const bool read_error = std::ferror(source) != 0;

        std::fclose(source);

        if (std::fclose(destination) != 0 || read_error)
            return false;

        return true;
    }

    bool find_target(astia::ext4::volume& v, u32& number, inode_record& node) {
        inode_record root;
        inode_record etc;

        u32 found = 0;
        u8  type  = 0;

        if (!v.read_inode(2, root) ||
            !astia::ext4::directory::find(v, root, "etc", found, type) ||
            !v.read_inode(found, etc) ||
            !astia::ext4::directory::find(v, etc, "known.txt", found, type) ||
            !v.read_inode(found, node))
            return false;

        number = found;

        return true;
    }

    bool inode_location(astia::ext4::volume& v, const inode_record& node, u64& block,
                        u32& offset) {
        const u32 group = (node.number - 1) / v.inodes_per_group();
        const u32 index = (node.number - 1) % v.inodes_per_group();

        group_descriptor descriptor;

        if (!v.read_group(group, descriptor))
            return false;

        const u64 table = descriptor.inode_table();
        if (table == 0)
            return false;

        const u64 within = static_cast<u64>(index) * v.inode_size();

        block  = table + within / v.block_size();
        offset = static_cast<u32>(within % v.block_size());

        return offset + v.inode_size() <= v.block_size();
    }

    bool enable_journal_checksum(astia::ext4::volume& v) {
        inode_record node;

        if (!v.read_inode(journal_inode, node))
            return false;

        u64 physical = 0;

        if (!astia::ext4::extent::map(v, node, 0, physical) || physical == 0)
            return false;

        u8 block[4096];

        if (!v.read_block(physical, block))
            return false;

        const u32 incompat = be<u32>::load(block + 0x28);

        if ((incompat & astia::ext4::journal_incompat_csum_v3) != 0)
            return true;

        be<u32>(incompat | astia::ext4::journal_incompat_csum_v3).store(block + 0x28);

        block[0x50] = astia::ext4::journal_checksum_crc32c;

        be<u32>(0).store(block + 0xFC);

        const u32 checksum = astia::ext4::crc32c(~u32{0}, block, v.block_size());

        be<u32>(checksum).store(block + 0xFC);

        return v.write_block(physical, block);
    }

    void build_content(u8* block) {
        for (u32 i = 0; i < test_block_size; ++i) {
            block[i] = 0;
        }

        for (usz i = 0; i < sizeof payload - 1; ++i) {
            block[i] = static_cast<u8>(payload[i]);
        }
    }

    bool stage_transaction(astia::ext4::volume& v, bool crash) {
        inode_record node;

        u32 number = 0;

        if (!check(find_target(v, number, node), "locate fixture file"))
            return false;

        u64 data_block = 0;

        if (!check(astia::ext4::extent::map(v, node, 0, data_block) && data_block != 0,
                   "map fixture data block"))
            return false;

        u64 inode_block  = 0;
        u32 inode_offset = 0;

        if (!check(inode_location(v, node, inode_block, inode_offset),
                   "locate fixture inode block"))
            return false;

        u8 inode_bytes[4096];

        if (!check(v.read_block(inode_block, inode_bytes), "read fixture inode block"))
            return false;

        node.set_size(target_size);
        node.set_mtime(target_mtime);
        node.compute_checksum(v.checksum_seed());

        for (u32 i = 0; i < v.inode_size(); ++i) {
            inode_bytes[inode_offset + i] = node.raw[i];
        }

        u8 stale[4096];

        for (u32 i = 0; i < sizeof stale; ++i) {
            stale[i] = 0xA5;
        }

        u8 content[4096];

        build_content(content);

        if (!check(enable_journal_checksum(v), "enable journal checksums"))
            return false;

        journal record;

        if (!check(record.open(v, journal_inode), "open journal") ||
            !check(record.begin(v), "begin transaction") ||
            !check(record.stage(v, data_block, stale), "stage stale data block") ||
            !check(record.stage(v, data_block, content), "stage data block") ||
            !check(record.stage(v, inode_block, inode_bytes), "stage inode block"))
            return false;

        if (crash)
            journal::test_set_crash_after_commit(true);

        return check(record.commit(v), "commit transaction");
    }

    template <typename T>
    bool drive(astia::core::task<T>& task) {
        for (u32 i = 0; i < 1000000 && !task.done(); ++i) {
            task.resume();
        }

        return task.done() && !task.failed() && task.value() != nullptr;
    }

    bool stage_transaction_async(astia::ext4::volume& v) {
        inode_record node;

        u32 number = 0;

        if (!check(find_target(v, number, node), "locate fixture file"))
            return false;

        u64 data_block = 0;

        if (!check(astia::ext4::extent::map(v, node, 0, data_block) && data_block != 0,
                   "map fixture data block"))
            return false;

        u64 inode_block  = 0;
        u32 inode_offset = 0;

        if (!check(inode_location(v, node, inode_block, inode_offset),
                   "locate fixture inode block"))
            return false;

        u8 inode_bytes[4096];

        if (!check(v.read_block(inode_block, inode_bytes), "read fixture inode block"))
            return false;

        node.set_size(target_size);
        node.set_mtime(target_mtime);
        node.compute_checksum(v.checksum_seed());

        for (u32 i = 0; i < v.inode_size(); ++i) {
            inode_bytes[inode_offset + i] = node.raw[i];
        }

        u8 stale[4096];

        for (u32 i = 0; i < sizeof stale; ++i) {
            stale[i] = 0xA5;
        }

        u8 content[4096];

        build_content(content);

        if (!check(enable_journal_checksum(v), "enable journal checksums"))
            return false;

        journal record;

        if (!check(record.open(v, journal_inode), "open journal"))
            return false;

        auto begin = record.begin_async(v, {});

        if (!check(drive(begin) && *begin.value(), "begin transaction (async)"))
            return false;

        auto stale_stage = record.stage_async(v, data_block, stale, {});

        if (!check(drive(stale_stage) && *stale_stage.value(),
                   "stage stale data block (async)"))
            return false;

        auto stage = record.stage_async(v, data_block, content, {});

        if (!check(drive(stage) && *stage.value(), "stage data block (async)"))
            return false;

        auto inode_stage = record.stage_async(v, inode_block, inode_bytes, {});

        if (!check(drive(inode_stage) && *inode_stage.value(),
                   "stage inode block (async)"))
            return false;

        auto commit = record.commit_async(v, {});

        return check(drive(commit) && *commit.value(), "commit transaction (async)");
    }

    bool verify_target(astia::ext4::volume& v) {
        inode_record node;

        u32 number = 0;

        if (!check(find_target(v, number, node), "locate replayed file") ||
            !check(node.size() == target_size, "replayed size is 128") ||
            !check(node.mtime() == target_mtime, "replayed mtime"))
            return false;

        u64 data_block = 0;

        if (!check(astia::ext4::extent::map(v, node, 0, data_block) && data_block != 0,
                   "map replayed data block"))
            return false;

        u8 block[4096];

        if (!check(v.read_block(data_block, block), "read replayed block"))
            return false;

        u8 expected[4096];

        build_content(expected);

        for (u32 i = 0; i < target_size; ++i) {
            if (!check(block[i] == expected[i], "replayed content byte"))
                return false;
        }

        return true;
    }

    bool find_free_blocks(astia::ext4::volume& v, u64* blocks, u32 count) {
        const u32 per_group = v.blocks_per_group();

        u32 found = 0;

        for (u32 group = 0; group < v.group_count() && found < count; ++group) {
            group_descriptor descriptor;

            if (!v.read_group(group, descriptor))
                return false;

            u8 bitmap[4096];

            if (!v.read_block(descriptor.block_bitmap(), bitmap))
                return false;

            const u64 group_start = static_cast<u64>(v.first_data_block()) +
                                    static_cast<u64>(group) * per_group;

            for (u32 index = 0; index < per_group && found < count; ++index) {
                const u32 byte = index / 8;
                const u32 bit  = index % 8;

                if (byte >= v.block_size())
                    break;

                if ((bitmap[byte] & static_cast<u8>(1u << bit)) != 0)
                    continue;

                const u64 block = group_start + index;

                if (block >= v.blocks_count())
                    break;

                blocks[found++] = block;
            }
        }

        return found == count;
    }

    bool defer_guard_test(astia::ext4::volume& v) {
        constexpr u32 block_count = 256;

        u64 blocks[block_count]{};

        if (!check(find_free_blocks(v, blocks, block_count),
                   "locate free blocks for the defer test"))
            return false;

        journal record;

        if (!check(record.open(v, journal_inode), "open journal for the defer test"))
            return false;

        u8 content[4096];

        for (u32 i = 0; i < test_block_size; ++i) {
            content[i] = static_cast<u8>(0x40 ^ i);
        }

        u8 original[4096];
        u8 after[4096];

        if (!check(v.read_home_block(blocks[0], original), "read the defer probe block"))
            return false;

        v.attach_journal(&record);
        v.set_deferred_auto_commit(true);

        u32  staged  = 0;
        bool refused = false;

        for (u32 i = 0; i < block_count; ++i) {
            if (!v.write_block(blocks[i], content)) {
                refused = true;

                break;
            }

            ++staged;
        }

        v.set_deferred_auto_commit(false);

        const bool aborted = v.abort_transaction();

        v.attach_journal(nullptr);

        std::printf("DEFER_STAGED %u/%u\n", static_cast<unsigned>(staged),
                    static_cast<unsigned>(block_count));

        if (!check(refused, "deferred staging refuses to auto-commit") ||
            !check(staged != 0 && staged < block_count,
                   "deferred staging stops before every block fits") ||
            !check(aborted, "deferred transaction aborts") ||
            !check(!record.requires_recovery(), "aborted deferred journal is clean") ||
            !check(v.read_home_block(blocks[0], after),
                   "re-read the defer probe block") ||
            !check(std::memcmp(after, original, test_block_size) == 0,
                   "aborted deferred transaction left the home block unchanged"))
            return false;

        v.attach_journal(&record);

        bool staged_all = true;

        for (u32 i = 0; i < block_count; ++i) {
            if (!v.write_block(blocks[i], content)) {
                staged_all = false;

                break;
            }
        }

        const bool committed = v.commit();

        v.attach_journal(nullptr);

        if (!check(staged_all, "unguarded staging accepts every block") ||
            !check(committed, "unguarded sequence commits") ||
            !check(!record.requires_recovery(), "committed journal is clean"))
            return false;

        for (u32 i = 0; i < block_count; ++i) {
            if (!check(v.read_home_block(blocks[i], after),
                       "re-read the committed block") ||
                !check(std::memcmp(after, content, test_block_size) == 0,
                       "unguarded auto-commit wrote every home block"))
                return false;
        }

        return true;
    }

    bool deferred_operations_test(astia::ext4::volume& v) {
        inode_record node;

        u32 number = 0;

        if (!check(find_target(v, number, node), "locate defer-ops file"))
            return false;

        u64 block = 0;

        if (!check(astia::ext4::extent::map(v, node, 0, block) && block != 0,
                   "map defer-ops data block"))
            return false;

        if (!check(enable_journal_checksum(v), "enable defer-ops journal"))
            return false;

        journal record;

        if (!check(record.open(v, journal_inode), "open defer-ops journal"))
            return false;

        const u32 block_bytes = v.block_size();

        auto fill = [&](u8* out, u8 seed) {
            for (u32 i = 0; i < block_bytes; ++i) {
                out[i] = static_cast<u8>(seed ^ (i * 13u));
            }
        };

        u8 first[4096];
        u8 second[4096];
        u8 third[4096];
        u8 readback[4096];

        fill(first, 0x21);
        fill(second, 0x42);
        fill(third, 0x63);

        v.attach_journal(&record);

        if (!check(v.write_block(block, first), "stage deferred op1"))
            return false;

        v.finish_operation();

        if (!check(record.active() && !record.requires_recovery(),
                   "finished operation keeps transaction pending") ||
            !check(v.read_block(block, readback), "read staged op1 block") ||
            !check(std::memcmp(readback, first, block_bytes) == 0,
                   "op1 staged value visible"))
            return false;

        if (!check(v.write_block(block, second), "stage overwritten op2"))
            return false;

        if (!check(v.abort_transaction(), "abort op2 savepoint") ||
            !check(record.active() && !record.requires_recovery(),
                   "aborting op2 keeps earlier transaction") ||
            !check(v.read_block(block, readback), "read restored op1 block") ||
            !check(std::memcmp(readback, first, block_bytes) == 0,
                   "op2 rollback restores earlier staged value"))
            return false;

        if (!check(v.write_block(block, third), "stage deferred op3"))
            return false;

        v.finish_operation();

        if (!check(record.active() && !record.requires_recovery(),
                   "finished op3 still defers commit") ||
            !check(v.read_block(block, readback), "read staged op3 block") ||
            !check(std::memcmp(readback, third, block_bytes) == 0,
                   "op3 staged value visible") ||
            !check(v.sync(), "sync deferred operations") ||
            !check(!record.requires_recovery(), "deferred sync leaves clean journal") ||
            !check(v.read_home_block(block, readback), "read committed op3 home block") ||
            !check(std::memcmp(readback, third, block_bytes) == 0,
                   "sync checkpoints latest staged value"))
            return false;

        u8 fourth[4096];

        fill(fourth, 0x84);

        if (!check(v.write_block(block, fourth), "stage aborted op4"))
            return false;

        if (!check(v.abort_transaction(), "abort standalone op4") ||
            !check(!record.active(), "standalone abort ends transaction") ||
            !check(v.read_block(block, readback), "read home after standalone abort") ||
            !check(std::memcmp(readback, third, block_bytes) == 0,
                   "standalone abort leaves committed block intact"))
            return false;

        v.attach_journal(nullptr);

        return true;
    }

    bool fail_stop_test(astia::ext4::volume& v) {
        inode_record node;

        u32 number = 0;

        if (!check(find_target(v, number, node), "locate fail-stop file"))
            return false;

        u64 inode_block  = 0;
        u32 inode_offset = 0;

        if (!check(inode_location(v, node, inode_block, inode_offset),
                   "locate fail-stop inode block") ||
            !check(enable_journal_checksum(v), "enable fail-stop journal"))
            return false;

        u8 staged[4096];

        if (!check(v.read_block(inode_block, staged), "read fail-stop metadata block"))
            return false;

        journal record;

        if (!check(record.open(v, journal_inode), "open fail-stop journal") ||
            !check(record.begin(v), "begin fail-stop transaction") ||
            !check(record.stage(v, inode_block, staged),
                   "stage fail-stop metadata block"))
            return false;

        v.attach_journal(&record);
        journal::test_set_commit_failure(true);

        const bool committed = v.commit();

        journal::test_set_commit_failure(false);

        if (!check(!committed, "failed checkpoint reported") ||
            !check(v.failed(), "volume records the failed checkpoint"))
            return false;

        u8 readable[4096];

        if (!check(v.read_block(inode_block, readable),
                   "reads continue after a failed checkpoint"))
            return false;

        const bool refused = check(!v.write_block(inode_block, staged),
                                   "write_block refused after failure") &&
                             check(!v.write_bytes(1024, staged, 1024),
                                   "write_bytes refused after failure") &&
                             check(!v.write_data_block(inode_block, staged),
                                   "write_data_block refused after failure") &&
                             check(!v.write_home_block(inode_block, staged),
                                   "write_home_block refused after failure") &&
                             check(!v.sync(), "sync refused after failure") &&
                             check(!v.commit(), "commit refused after failure");

        v.attach_journal(nullptr);

        return refused;
    }
} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::printf("usage: %s MODE INPUT OUTPUT\n", argv[0]);

        return 2;
    }

    const char* mode   = argv[1];
    const char* input  = argv[2];
    const char* output = argv[3];

    if (!copy_bytes_file(input, output)) {
        std::printf("FAIL: copy image\n");

        return 1;
    }

    host_device device;

    device.file = std::fopen(output, "r+b");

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

    device_io io{device_read, device_write, nullptr,
                 &device,     device.size,  test_block_size};

    astia::ext4::volume v;

    if (!check(v.open(io, true), "open volume") ||
        !check(v.block_size() == test_block_size, "block size is 1024"))
        return 1;

    bool ok = false;

    if (std::strcmp(mode, "--commit") == 0) {
        ok = stage_transaction(v, false) && check(v.sync(), "sync volume");
    }
    else if (std::strcmp(mode, "--commit-async") == 0) {
        ok = stage_transaction_async(v) && verify_target(v) &&
             check(v.sync(), "sync volume");
    }
    else if (std::strcmp(mode, "--crash") == 0) {
        ok = stage_transaction(v, true);
    }
    else if (std::strcmp(mode, "--recover") == 0) {
        journal record;

        ok = check(record.open(v, journal_inode), "open journal") &&
             check(record.requires_recovery(), "journal requires recovery") &&
             check(record.recover(v), "recover journal") &&
             check(!record.requires_recovery(), "journal is clean") && verify_target(v) &&
             check(v.sync(), "sync recovered volume");
    }
    else if (std::strcmp(mode, "--commit-fail") == 0) {
        ok = fail_stop_test(v);
    }
    else if (std::strcmp(mode, "--defer-ops") == 0) {
        ok = deferred_operations_test(v);
    }
    else if (std::strcmp(mode, "--defer") == 0) {
        ok = defer_guard_test(v) && check(v.sync(), "sync deferred volume");
    }
    else if (std::strcmp(mode, "--revoke-reset") == 0) {
        journal record;

        constexpr u64 revoked_block   = 0x1234;
        constexpr u32 revoke_sequence = 2;

        ok = check(record.test_add_revoke(revoked_block, revoke_sequence),
                   "insert test revoke") &&
             check(record.test_revoked(revoked_block, 1),
                   "revoke suppresses an earlier transaction") &&
             check(record.test_revoked(revoked_block, revoke_sequence),
                   "revoke suppresses its own transaction") &&
             check(!record.test_revoked(revoked_block, revoke_sequence + 1),
                   "revoke does not suppress a later transaction");

        record.test_reset_replay();

        ok = ok &&
             check(record.test_revoked(revoked_block, revoke_sequence),
                   "revoke survives the recovery replay reset") &&
             check(!record.test_revoked(revoked_block, revoke_sequence + 1),
                   "later transaction still replays after the reset");
    }
    else {
        std::printf("FAIL: unknown mode %s\n", mode);

        return 2;
    }

    if (std::fclose(device.file) != 0)
        ok = false;

    if (!ok)
        return 1;

    std::printf("OK\n");

    return 0;
}
