#include "disk.hpp"

#include <astia/arch/cpu.hpp>

#include "journal.hpp"
#include "task_result.hpp"

#include <new>

namespace astia::ext4 {
    namespace {
        constexpr u16 superblock_magic_value = 0xEF53;
        constexpr u32 crc32c_polynomial      = 0x82F63B78u;
        constexpr u32 superblock_block       = 1024;
        constexpr u32 superblock_checksum    = 0x3FC;
        constexpr u32 superblock_kbytes      = 0x178;
        constexpr u32 group_count_limit      = 1u << 24;

        constexpr u32 inode_atime_offset        = 0x08;
        constexpr u32 inode_ctime_offset        = 0x0C;
        constexpr u32 inode_mtime_offset        = 0x10;
        constexpr u32 inode_extra_isize_offset  = 0x80;
        constexpr u32 inode_ctime_extra_offset  = 0x84;
        constexpr u32 inode_mtime_extra_offset  = 0x88;
        constexpr u32 inode_atime_extra_offset  = 0x8C;
        constexpr u32 inode_crtime_offset       = 0x90;
        constexpr u32 inode_crtime_extra_offset = 0x94;
        constexpr u32 inode_extra_base          = 128;
        constexpr u32 inode_xattr_magic         = 0xEA020000;
        constexpr u32 inode_xattr_system_index  = 7;
        constexpr u32 inode_xattr_header_size   = 16;
        constexpr u32 nanoseconds_per_second    = 1'000'000'000u;

        void copy_bytes(u8* destination, const u8* source, usz length) {
            for (usz i = 0; i < length; ++i) {
                destination[i] = source[i];
            }
        }

        bool add_overflow(u64 left, u64 right, u64& result) {
            if (right > ~u64{0} - left)
                return true;

            result = left + right;

            return false;
        }

        bool mul_overflow(u64 left, u64 right, u64& result) {
            if (left != 0 && right > ~u64{0} / left)
                return true;

            result = left * right;

            return false;
        }

        bool is_power_of_two(u32 value) {
            return value != 0 && (value & (value - 1)) == 0;
        }

        void copy_text(u8* destination, u32 capacity, const char* source) {
            u32 index = 0;

            if (source != nullptr) {
                while (index < capacity && source[index] != '\0') {
                    destination[index] = static_cast<u8>(source[index]);

                    ++index;
                }
            }

            while (index < capacity) {
                destination[index++] = 0;
            }
        }

        u32 next_mmp_sequence(u32 current) {
            if (current == mmp_seq_clean || current >= mmp_sequence_limit - 1)
                return 1;

            return current + 1;
        }

        bool has_backup_superblock(const superblock& sb, u32 group) {
            if ((sb.feature_compat() & compat_sparse_super2) != 0)
                return group == 0 || group == sb.backup_bgs(0) ||
                       group == sb.backup_bgs(1);

            if ((sb.feature_ro_compat() & ro_sparse_super) == 0)
                return true;

            if (group <= 1)
                return true;

            static constexpr u32 bases[3] = {3, 5, 7};

            for (u32 index = 0; index < 3; ++index) {
                const u32 base  = bases[index];
                u64       value = base;

                while (value < group && value <= group / base) {
                    value *= base;
                }

                if (value == group)
                    return true;
            }

            return false;
        }
    } // namespace

    u32 crc32c(u32 seed, const void* data, usz length) {
        u32 crc = seed;

        const auto* bytes = static_cast<const u8*>(data);

        for (usz i = 0; i < length; ++i) {
            crc ^= bytes[i];

            for (u32 bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (crc32c_polynomial & static_cast<u32>(-(crc & 1u)));
            }
        }

        return crc;
    }

    u32 orphan_block_checksum(u32 seed, u32 inode_number, u32 generation, u64 physical,
                              const void* block, u32 block_size) {
        if (block == nullptr || block_size < 12)
            return 0;

        u8 header[16];

        store32(header, inode_number);
        store32(header + 4, generation);
        store64(header + 8, physical);

        u32 crc = crc32c(seed, header, 8);

        crc = crc32c(crc, header + 8, 8);

        return crc32c(crc, block, block_size - 8);
    }

    u32 mmp_block_checksum(u32 seed, const void* block) {
        if (block == nullptr)
            return 0;

        return crc32c(seed, block, mmp_checksum_offset);
    }

    void mmp_encode(void* block, u32 block_size, u32 sequence, u64 time, u16 interval,
                    const char* nodename, const char* bdevname, u32 seed,
                    bool metadata_csum) {
        if (block == nullptr || block_size < mmp_checksum_offset + 4)
            return;

        auto* bytes = static_cast<u8*>(block);

        for (u32 index = 0; index < block_size; ++index) {
            bytes[index] = 0;
        }

        store32(bytes, mmp_magic);
        store32(bytes + 4, sequence);
        store64(bytes + 8, time);
        copy_text(bytes + mmp_nodename_offset, mmp_nodename_size, nodename);
        copy_text(bytes + mmp_bdevname_offset, mmp_bdevname_size, bdevname);
        store16(bytes + mmp_interval_offset, interval);

        if (metadata_csum) {
            store32(bytes + mmp_checksum_offset, 0);
            store32(bytes + mmp_checksum_offset, mmp_block_checksum(seed, bytes));
        }
    }

    bool mmp_valid(const void* block, u32 block_size, u32 seed, bool metadata_csum) {
        if (block == nullptr || block_size < mmp_checksum_offset + 4)
            return false;

        const auto* bytes = static_cast<const u8*>(block);

        if (load32(bytes) != mmp_magic)
            return false;

        if (!metadata_csum)
            return true;

        return load32(bytes + mmp_checksum_offset) == mmp_block_checksum(seed, bytes);
    }

    bool mmp_writer_active(u32 sequence, u64 time, u16 interval, u64 now, bool have_now) {
        if (sequence == mmp_seq_clean)
            return false;

        if (sequence == mmp_seq_fsck)
            return true;

        // Without a wall clock a non-clean sequence cannot be aged out, and a
        // zero or future timestamp means the writer never completed a
        // heartbeat: treat both as an active mount.
        if (!have_now || time == 0 || now < time)
            return true;

        const u64 limit = interval == 0 ? mmp_default_interval : interval;

        return now - time <= limit;
    }

    bool superblock::parse(const u8* bytes) {
        if (bytes == nullptr)
            return false;

        copy_bytes(raw, bytes, sizeof raw);

        valid = get16(0x38) == superblock_magic_value;

        return valid;
    }

    void superblock::compute_checksum() {
        if ((get32(0x64) & ro_metadata_csum) == 0)
            return;

        set32(superblock_checksum, 0);
        set32(superblock_checksum, crc32c(~u32{0}, raw, superblock_checksum));
    }

    bool superblock::verify_checksum() const {
        if ((get32(0x64) & ro_metadata_csum) == 0)
            return true;

        u8 copy[sizeof raw];

        copy_bytes(copy, raw, sizeof raw);

        store32(copy + superblock_checksum, 0);

        return crc32c(~u32{0}, copy, superblock_checksum) == get32(superblock_checksum);
    }

    void superblock::store(u8* output) const {
        if (output == nullptr)
            return;

        copy_bytes(output, raw, sizeof raw);
    }

    u32 superblock::inodes_count() const {
        return get32(0x00);
    }

    void superblock::set_inodes_count(u32 value) {
        set32(0x00, value);
    }

    u64 superblock::blocks_count() const {
        return static_cast<u64>(get32(0x04)) | static_cast<u64>(get32(0x150)) << 32;
    }

    void superblock::set_blocks_count(u64 value) {
        set32(0x04, static_cast<u32>(value));
        set32(0x150, static_cast<u32>(value >> 32));
    }

    u64 superblock::free_blocks_count() const {
        return static_cast<u64>(get32(0x0C)) | static_cast<u64>(get32(0x158)) << 32;
    }

    void superblock::set_free_blocks_count(u64 value) {
        set32(0x0C, static_cast<u32>(value));
        set32(0x158, static_cast<u32>(value >> 32));
    }

    u32 superblock::free_inodes_count() const {
        return get32(0x10);
    }

    void superblock::set_free_inodes_count(u32 value) {
        set32(0x10, value);
    }

    u32 superblock::first_data_block() const {
        return get32(0x14);
    }

    void superblock::set_first_data_block(u32 value) {
        set32(0x14, value);
    }

    u32 superblock::log_block_size() const {
        return get32(0x18);
    }

    void superblock::set_log_block_size(u32 value) {
        set32(0x18, value);
    }

    u32 superblock::log_cluster_size() const {
        return get32(0x1C);
    }

    void superblock::set_log_cluster_size(u32 value) {
        set32(0x1C, value);
    }

    u32 superblock::blocks_per_group() const {
        return get32(0x20);
    }

    void superblock::set_blocks_per_group(u32 value) {
        set32(0x20, value);
    }

    u32 superblock::clusters_per_group() const {
        return get32(0x24);
    }

    void superblock::set_clusters_per_group(u32 value) {
        set32(0x24, value);
    }

    u32 superblock::inodes_per_group() const {
        return get32(0x28);
    }

    void superblock::set_inodes_per_group(u32 value) {
        set32(0x28, value);
    }

    u32 superblock::mtime() const {
        return get32(0x2C);
    }

    void superblock::set_mtime(u32 value) {
        set32(0x2C, value);
    }

    u32 superblock::wtime() const {
        return get32(0x30);
    }

    void superblock::set_wtime(u32 value) {
        set32(0x30, value);
    }

    u16 superblock::mnt_count() const {
        return get16(0x34);
    }

    void superblock::set_mnt_count(u16 value) {
        set16(0x34, value);
    }

    u16 superblock::max_mnt_count() const {
        return get16(0x36);
    }

    void superblock::set_max_mnt_count(u16 value) {
        set16(0x36, value);
    }

    u16 superblock::magic() const {
        return get16(0x38);
    }

    void superblock::set_magic(u16 value) {
        set16(0x38, value);
    }

    u16 superblock::state() const {
        return get16(0x3A);
    }

    void superblock::set_state(u16 value) {
        set16(0x3A, value);
    }

    u16 superblock::errors() const {
        return get16(0x3C);
    }

    void superblock::set_errors(u16 value) {
        set16(0x3C, value);
    }

    u32 superblock::lastcheck() const {
        return get32(0x40);
    }

    void superblock::set_lastcheck(u32 value) {
        set32(0x40, value);
    }

    u32 superblock::checkinterval() const {
        return get32(0x44);
    }

    void superblock::set_checkinterval(u32 value) {
        set32(0x44, value);
    }

    u32 superblock::rev_level() const {
        return get32(0x4C);
    }

    void superblock::set_rev_level(u32 value) {
        set32(0x4C, value);
    }

    u32 superblock::first_ino() const {
        return get32(0x54);
    }

    void superblock::set_first_ino(u32 value) {
        set32(0x54, value);
    }

    u16 superblock::inode_size() const {
        return get16(0x58);
    }

    void superblock::set_inode_size(u16 value) {
        set16(0x58, value);
    }

    u16 superblock::block_group_nr() const {
        return get16(0x5A);
    }

    void superblock::set_block_group_nr(u16 value) {
        set16(0x5A, value);
    }

    u32 superblock::feature_compat() const {
        return get32(0x5C);
    }

    void superblock::set_feature_compat(u32 value) {
        set32(0x5C, value);
    }

    u32 superblock::feature_incompat() const {
        return get32(0x60);
    }

    void superblock::set_feature_incompat(u32 value) {
        set32(0x60, value);
    }

    u32 superblock::feature_ro_compat() const {
        return get32(0x64);
    }

    void superblock::set_feature_ro_compat(u32 value) {
        set32(0x64, value);
    }

    const u8* superblock::uuid() const {
        return raw + 0x68;
    }

    void superblock::set_uuid(const u8* value) {
        set_bytes(0x68, value, 16);
    }

    const u8* superblock::volume_name() const {
        return raw + 0x78;
    }

    void superblock::set_volume_name(const u8* value) {
        set_bytes(0x78, value, 16);
    }

    const u8* superblock::last_mounted() const {
        return raw + 0x88;
    }

    void superblock::set_last_mounted(const u8* value) {
        set_bytes(0x88, value, 64);
    }

    u32 superblock::journal_inum() const {
        return get32(0xE0);
    }

    void superblock::set_journal_inum(u32 value) {
        set32(0xE0, value);
    }

    u32 superblock::journal_dev() const {
        return get32(0xE4);
    }

    void superblock::set_journal_dev(u32 value) {
        set32(0xE4, value);
    }

    u32 superblock::last_orphan() const {
        return get32(0xE8);
    }

    void superblock::set_last_orphan(u32 value) {
        set32(0xE8, value);
    }

    u32 superblock::orphan_file_inum() const {
        return get32(0x280);
    }

    void superblock::set_orphan_file_inum(u32 value) {
        set32(0x280, value);
    }

    u32 superblock::user_quota_inum() const {
        return get32(0x240);
    }

    u32 superblock::group_quota_inum() const {
        return get32(0x244);
    }

    u32 superblock::project_quota_inum() const {
        return get32(0x26C);
    }

    const u8* superblock::journal_uuid() const {
        return raw + 0xD0;
    }

    void superblock::set_journal_uuid(const u8* value) {
        set_bytes(0xD0, value, 16);
    }

    u32 superblock::hash_seed(u32 index) const {
        if (index >= 4)
            return 0;

        return get32(0xEC + index * 4);
    }

    void superblock::set_hash_seed(u32 index, u32 value) {
        if (index >= 4)
            return;

        set32(0xEC + index * 4, value);
    }

    u8 superblock::def_hash_version() const {
        return raw[0xFC];
    }

    void superblock::set_def_hash_version(u8 value) {
        raw[0xFC] = value;
    }

    u16 superblock::desc_size() const {
        return get16(0xFE);
    }

    void superblock::set_desc_size(u16 value) {
        set16(0xFE, value);
    }

    u32 superblock::default_mount_opts() const {
        return get32(0x100);
    }

    void superblock::set_default_mount_opts(u32 value) {
        set32(0x100, value);
    }

    u32 superblock::first_meta_bg() const {
        return get32(0x104);
    }

    void superblock::set_first_meta_bg(u32 value) {
        set32(0x104, value);
    }

    u32 superblock::reserved_gdt_blocks() const {
        return get16(0xCE);
    }

    u32 superblock::backup_bgs(u32 index) const {
        if (index > 1)
            return 0;

        return get32(0x24C + index * 4);
    }

    u32 superblock::mkfs_time() const {
        return get32(0x108);
    }

    void superblock::set_mkfs_time(u32 value) {
        set32(0x108, value);
    }

    u16 superblock::want_extra_isize() const {
        return get16(0x15E);
    }

    void superblock::set_want_extra_isize(u16 value) {
        set16(0x15E, value);
    }

    u64 superblock::kbytes_written() const {
        return get64(superblock_kbytes);
    }

    void superblock::set_kbytes_written(u64 value) {
        set64(superblock_kbytes, value);
    }

    void superblock::add_kbytes_written(u64 amount) {
        const u64 current = get64(superblock_kbytes);

        set64(superblock_kbytes, amount > ~u64{0} - current ? ~u64{0} : current + amount);
    }

    u32 superblock::flags() const {
        return get32(0x160);
    }

    void superblock::set_flags(u32 value) {
        set32(0x160, value);
    }

    u8 superblock::checksum_type() const {
        return raw[0x175];
    }

    void superblock::set_checksum_type(u8 value) {
        raw[0x175] = value;
    }

    u32 superblock::checksum_seed() const {
        return get32(0x270);
    }

    void superblock::set_checksum_seed(u32 value) {
        set32(0x270, value);
    }

    u32 superblock::checksum() const {
        return get32(superblock_checksum);
    }

    void superblock::set_checksum(u32 value) {
        set32(superblock_checksum, value);
    }

    u16 superblock::mmp_update_interval() const {
        return get16(0x166);
    }

    void superblock::set_mmp_update_interval(u16 value) {
        set16(0x166, value);
    }

    u64 superblock::mmp_block() const {
        return get64(0x168);
    }

    void superblock::set_mmp_block(u64 value) {
        set64(0x168, value);
    }

    u16 superblock::get16(u32 offset) const {
        return load16(raw + offset);
    }

    void superblock::set16(u32 offset, u16 value) {
        store16(raw + offset, value);
    }

    u32 superblock::get32(u32 offset) const {
        return load32(raw + offset);
    }

    void superblock::set32(u32 offset, u32 value) {
        store32(raw + offset, value);
    }

    u64 superblock::get64(u32 offset) const {
        return load64(raw + offset);
    }

    void superblock::set64(u32 offset, u64 value) {
        store64(raw + offset, value);
    }

    void superblock::get_bytes(u32 offset, u8* destination, u32 length) const {
        copy_bytes(destination, raw + offset, length);
    }

    void superblock::set_bytes(u32 offset, const u8* source, u32 length) {
        if (source == nullptr)
            return;

        copy_bytes(raw + offset, source, length);
    }

    bool group_descriptor::parse(const u8* bytes) {
        if (bytes == nullptr)
            return false;

        copy_bytes(raw, bytes, sizeof raw);

        return true;
    }

    void group_descriptor::compute_checksum(u32 group, u32 seed, u32 desc_size) {
        if (desc_size < 32 || desc_size > sizeof raw)
            return;

        u8 copy[sizeof raw];

        copy_bytes(copy, raw, sizeof raw);
        store16(copy + 0x1E, 0);

        u8 group_bytes[4];

        store32(group_bytes, group);

        const u32 first  = crc32c(seed, group_bytes, sizeof group_bytes);
        const u16 actual = static_cast<u16>(crc32c(first, copy, desc_size));

        store16(raw + 0x1E, actual);
    }

    bool group_descriptor::verify_checksum(u32 group, u32 seed, u32 desc_size) const {
        if (desc_size < 32 || desc_size > sizeof raw)
            return false;

        u8 copy[sizeof raw];

        copy_bytes(copy, raw, sizeof raw);

        const u16 expected = load16(copy + 0x1E);

        store16(copy + 0x1E, 0);

        u8 group_bytes[4];

        store32(group_bytes, group);

        const u32 first  = crc32c(seed, group_bytes, sizeof group_bytes);
        const u16 actual = static_cast<u16>(crc32c(first, copy, desc_size));

        return actual == expected;
    }

    u32 group_descriptor::block_bitmap_checksum(u32 seed, const void* bitmap, u32 bytes) {
        return crc32c(seed, bitmap, bytes);
    }

    u32 group_descriptor::inode_bitmap_checksum(u32 seed, const void* bitmap, u32 bytes) {
        return block_bitmap_checksum(seed, bitmap, bytes);
    }

    u64 group_descriptor::block_bitmap() const {
        return static_cast<u64>(get32(0x00)) | static_cast<u64>(get32(0x20)) << 32;
    }

    void group_descriptor::set_block_bitmap(u64 value) {
        set32(0x00, static_cast<u32>(value));
        set32(0x20, static_cast<u32>(value >> 32));
    }

    u64 group_descriptor::inode_bitmap() const {
        return static_cast<u64>(get32(0x04)) | static_cast<u64>(get32(0x24)) << 32;
    }

    void group_descriptor::set_inode_bitmap(u64 value) {
        set32(0x04, static_cast<u32>(value));
        set32(0x24, static_cast<u32>(value >> 32));
    }

    u64 group_descriptor::inode_table() const {
        return static_cast<u64>(get32(0x08)) | static_cast<u64>(get32(0x28)) << 32;
    }

    void group_descriptor::set_inode_table(u64 value) {
        set32(0x08, static_cast<u32>(value));
        set32(0x28, static_cast<u32>(value >> 32));
    }

    u32 group_descriptor::free_blocks_count() const {
        return static_cast<u32>(get16(0x0C)) | static_cast<u32>(get16(0x2C)) << 16;
    }

    void group_descriptor::set_free_blocks_count(u32 value) {
        set16(0x0C, static_cast<u16>(value));
        set16(0x2C, static_cast<u16>(value >> 16));
    }

    u32 group_descriptor::free_inodes_count() const {
        return static_cast<u32>(get16(0x0E)) | static_cast<u32>(get16(0x2E)) << 16;
    }

    void group_descriptor::set_free_inodes_count(u32 value) {
        set16(0x0E, static_cast<u16>(value));
        set16(0x2E, static_cast<u16>(value >> 16));
    }

    u32 group_descriptor::used_dirs_count() const {
        return static_cast<u32>(get16(0x10)) | static_cast<u32>(get16(0x30)) << 16;
    }

    void group_descriptor::set_used_dirs_count(u32 value) {
        set16(0x10, static_cast<u16>(value));
        set16(0x30, static_cast<u16>(value >> 16));
    }

    u16 group_descriptor::flags() const {
        return get16(0x12);
    }

    void group_descriptor::set_flags(u16 value) {
        set16(0x12, value);
    }

    u32 group_descriptor::exclude_bitmap() const {
        return get32(0x14);
    }

    void group_descriptor::set_exclude_bitmap(u32 value) {
        set32(0x14, value);
    }

    u16 group_descriptor::block_bitmap_csum_lo() const {
        return get16(0x18);
    }

    void group_descriptor::set_block_bitmap_csum_lo(u16 value) {
        set16(0x18, value);
    }

    u16 group_descriptor::block_bitmap_csum_hi() const {
        return get16(0x38);
    }

    void group_descriptor::set_block_bitmap_csum_hi(u16 value) {
        set16(0x38, value);
    }

    u16 group_descriptor::inode_bitmap_csum_lo() const {
        return get16(0x1A);
    }

    void group_descriptor::set_inode_bitmap_csum_lo(u16 value) {
        set16(0x1A, value);
    }

    u16 group_descriptor::inode_bitmap_csum_hi() const {
        return get16(0x3A);
    }

    void group_descriptor::set_inode_bitmap_csum_hi(u16 value) {
        set16(0x3A, value);
    }

    u16 group_descriptor::itable_unused() const {
        return get16(0x1C);
    }

    void group_descriptor::set_itable_unused(u16 value) {
        set16(0x1C, value);
    }

    u16 group_descriptor::itable_unused_hi() const {
        return get16(0x32);
    }

    void group_descriptor::set_itable_unused_hi(u16 value) {
        set16(0x32, value);
    }

    u16 group_descriptor::checksum() const {
        return get16(0x1E);
    }

    void group_descriptor::set_checksum(u16 value) {
        set16(0x1E, value);
    }

    u16 group_descriptor::get16(u32 offset) const {
        return load16(raw + offset);
    }

    void group_descriptor::set16(u32 offset, u16 value) {
        store16(raw + offset, value);
    }

    u32 group_descriptor::get32(u32 offset) const {
        return load32(raw + offset);
    }

    void group_descriptor::set32(u32 offset, u32 value) {
        store32(raw + offset, value);
    }

    bool inode_record::parse(const u8* bytes, u32 size, u32 inode_number) {
        if (bytes == nullptr || size < 128 || size > sizeof raw)
            return false;

        for (u32 i = 0; i < sizeof raw; ++i) {
            raw[i] = 0;
        }

        copy_bytes(raw, bytes, size);

        inode_size = size;
        number     = inode_number;

        return true;
    }

    node_type_sync inode_record::type() const {
        switch (mode() & 0xF000) {
        case 0x1000:
            return node_type_sync::fifo;
        case 0x2000:
            return node_type_sync::character;
        case 0x4000:
            return node_type_sync::directory;
        case 0x6000:
            return node_type_sync::block;
        case 0x8000:
            return node_type_sync::regular;
        case 0xA000:
            return node_type_sync::symlink;
        case 0xC000:
            return node_type_sync::socket;
        default:
            return node_type_sync::unknown;
        }
    }

    bool inode_record::is_directory() const {
        return type() == node_type_sync::directory;
    }

    bool inode_record::is_regular() const {
        return type() == node_type_sync::regular;
    }

    bool inode_record::is_inline() const {
        return (flags() & inode_inline_data) != 0;
    }

    bool inode_record::inline_system_data(u32& offset, u32& size) const {
        offset = 0;
        size   = 0;

        if (!is_inline() || inode_size < inode_extra_base)
            return false;

        const u32 header = inode_extra_base + extra_isize();
        const u32 limit  = inode_size;

        if (header > limit || limit - header < 4)
            return false;

        if (get32(header) != inode_xattr_magic)
            return false;

        const u32 first = header + 4;
        u32       entry = first;

        while (entry - first + inode_xattr_header_size <= limit - first) {
            const u8  name_len   = raw[entry];
            const u8  name_index = raw[entry + 1];
            const u32 value_offs = get16(entry + 2);
            const u32 value_inum = get32(entry + 4);
            const u32 value_size = get32(entry + 8);

            if (name_len == 0)
                return false;

            const u32 entry_size = inode_xattr_header_size + ((name_len + 3u) & ~u32{3});

            if (entry_size > limit - entry)
                return false;

            if (name_index == inode_xattr_system_index && name_len == 4 &&
                raw[entry + inode_xattr_header_size] == 'd' &&
                raw[entry + inode_xattr_header_size + 1] == 'a' &&
                raw[entry + inode_xattr_header_size + 2] == 't' &&
                raw[entry + inode_xattr_header_size + 3] == 'a') {
                if (value_inum != 0)
                    return false;

                const u32 value_offset = first + value_offs;

                if (value_offset > limit || value_size > limit - value_offset)
                    return false;

                offset = value_offset;
                size   = value_size;

                return true;
            }

            entry += entry_size;
        }

        return false;
    }

    u32 inode_record::inline_parent() const {
        return get32(0x28);
    }

    u64 inode_record::logical_block_at(u32 index) const {
        if (index >= 15)
            return 0;

        return load32(raw + 0x28 + index * 4);
    }

    bool inode_record::set_block_pointer(u32 index, u64 block) {
        if (index >= 15 || block > 0xFFFFFFFFu)
            return false;

        store32(raw + 0x28 + index * 4, static_cast<u32>(block));

        return true;
    }

    u8* inode_record::block_area() {
        return raw + 0x28;
    }

    const u8* inode_record::block_area() const {
        return raw + 0x28;
    }

    void inode_record::init_extent_root() {
        u8* area = block_area();

        for (u32 i = 0; i < 60; ++i) {
            area[i] = 0;
        }

        store16(area, extent_magic);
        store16(area + 2, 0);
        store16(area + 4, 4);
        store16(area + 6, 0);
        store32(area + 8, 0);
    }

    bool inode_record::has_checksum_hi() const {
        return inode_size >= 132 && extra_isize() >= 4;
    }

    u32 inode_record::checksum_value(u32 seed) const {
        u8 number_bytes[4];

        store32(number_bytes, number);

        const u32 first  = crc32c(seed, number_bytes, sizeof number_bytes);
        const u32 second = crc32c(first, raw + 0x64, 4);
        const u32 third  = crc32c(second, raw, 0x7C);

        const u8 zero[2] = {0, 0};

        u32 result = crc32c(third, zero, sizeof zero);

        if (has_checksum_hi()) {
            result = crc32c(result, raw + 0x7E, 0x82 - 0x7E);
            result = crc32c(result, zero, sizeof zero);
            result = crc32c(result, raw + 0x84, inode_size - 0x84);
        }
        else {
            result = crc32c(result, raw + 0x7E, inode_size - 0x7E);
        }

        return result;
    }

    void inode_record::compute_checksum(u32 seed) {
        const u32 value = checksum_value(seed);

        set_checksum_lo(static_cast<u16>(value));

        if (has_checksum_hi())
            set_checksum_hi(static_cast<u16>(value >> 16));
    }

    bool inode_record::verify_checksum(u32 seed) const {
        const u32 actual   = checksum_value(seed);
        const u32 expected = checksum();

        if (has_checksum_hi())
            return actual == expected;

        return (actual & 0xFFFFu) == (expected & 0xFFFFu);
    }

    u32 inode_record::checksum() const {
        u32 value = checksum_lo();

        if (has_checksum_hi())
            value |= static_cast<u32>(checksum_hi()) << 16;

        return value;
    }

    u16 inode_record::mode() const {
        return get16(0x00);
    }

    void inode_record::set_mode(u16 value) {
        set16(0x00, value);
    }

    u32 inode_record::uid() const {
        return static_cast<u32>(get16(0x02)) | static_cast<u32>(get16(0x78)) << 16;
    }

    void inode_record::set_uid(u32 value) {
        set16(0x02, static_cast<u16>(value));
        set16(0x78, static_cast<u16>(value >> 16));
    }

    u32 inode_record::gid() const {
        return static_cast<u32>(get16(0x18)) | static_cast<u32>(get16(0x7A)) << 16;
    }

    void inode_record::set_gid(u32 value) {
        set16(0x18, static_cast<u16>(value));
        set16(0x7A, static_cast<u16>(value >> 16));
    }

    u64 inode_record::size() const {
        return static_cast<u64>(get32(0x04)) | static_cast<u64>(get32(0x6C)) << 32;
    }

    void inode_record::set_size(u64 value) {
        set32(0x04, static_cast<u32>(value));
        set32(0x6C, static_cast<u32>(value >> 32));
    }

    u32 inode_record::atime() const {
        return get32(0x08);
    }

    void inode_record::set_atime(u32 value) {
        set32(0x08, value);
    }

    u32 inode_record::ctime() const {
        return get32(0x0C);
    }

    void inode_record::set_ctime(u32 value) {
        set32(0x0C, value);
    }

    u32 inode_record::mtime() const {
        return get32(0x10);
    }

    void inode_record::set_mtime(u32 value) {
        set32(0x10, value);
    }

    u32 inode_record::dtime() const {
        return get32(0x14);
    }

    void inode_record::set_dtime(u32 value) {
        set32(0x14, value);
    }

    u32 inode_record::atime_extra() const {
        return get32(0x8C);
    }

    void inode_record::set_atime_extra(u32 value) {
        set32(0x8C, value);
    }

    u32 inode_record::ctime_extra() const {
        return get32(0x84);
    }

    void inode_record::set_ctime_extra(u32 value) {
        set32(0x84, value);
    }

    u32 inode_record::mtime_extra() const {
        return get32(0x88);
    }

    void inode_record::set_mtime_extra(u32 value) {
        set32(0x88, value);
    }

    u32 inode_record::crtime() const {
        return get32(0x90);
    }

    void inode_record::set_crtime(u32 value) {
        set32(0x90, value);
    }

    u32 inode_record::crtime_extra() const {
        return get32(0x94);
    }

    void inode_record::set_crtime_extra(u32 value) {
        set32(inode_crtime_extra_offset, value);
    }

    bool inode_record::time_extra_fits(u32 offset) const {
        if (inode_size < inode_extra_base)
            return false;

        const u32 extra = extra_isize();

        if (extra > inode_size - inode_extra_base)
            return false;

        return inode_extra_base + extra >= offset + 4;
    }

    inode_time inode_record::read_time(u32 seconds_offset, u32 extra_offset) const {
        inode_time result;

        if (seconds_offset + 4 > inode_size)
            return result;

        if (seconds_offset >= inode_extra_base && !time_extra_fits(seconds_offset))
            return result;

        i64 seconds = static_cast<i32>(get32(seconds_offset));

        if (!time_extra_fits(extra_offset)) {
            result.seconds = static_cast<u64>(seconds);

            return result;
        }

        const u32 extra = get32(extra_offset);

        if ((extra & 3) != 0)
            seconds += static_cast<i64>(extra & 3) << 32;

        result.seconds     = static_cast<u64>(seconds);
        result.nanoseconds = extra >> 2;

        return result;
    }

    bool inode_record::write_time(u32 seconds_offset, u32 extra_offset, u64 seconds,
                                  u32 nanoseconds) {
        if (seconds_offset + 4 > inode_size)
            return false;

        if (seconds_offset >= inode_extra_base && !time_extra_fits(seconds_offset))
            return false;

        const u32 low = static_cast<u32>(seconds);

        set32(seconds_offset, low);

        if (!time_extra_fits(extra_offset))
            return false;

        if (nanoseconds >= nanoseconds_per_second)
            nanoseconds = nanoseconds_per_second - 1;

        const i64 base = static_cast<i64>(static_cast<i32>(static_cast<u32>(seconds)));
        const u32 epoch =
            static_cast<u32>(((static_cast<i64>(seconds) - base) >> 32) & 3);

        set32(extra_offset, static_cast<u32>(nanoseconds << 2) | epoch);

        return true;
    }

    inode_time inode_record::atime_time() const {
        return read_time(inode_atime_offset, inode_atime_extra_offset);
    }

    inode_time inode_record::ctime_time() const {
        return read_time(inode_ctime_offset, inode_ctime_extra_offset);
    }

    inode_time inode_record::mtime_time() const {
        return read_time(inode_mtime_offset, inode_mtime_extra_offset);
    }

    inode_time inode_record::crtime_time() const {
        return read_time(inode_crtime_offset, inode_crtime_extra_offset);
    }

    bool inode_record::set_atime_time(u64 seconds, u32 nanoseconds) {
        return write_time(inode_atime_offset, inode_atime_extra_offset, seconds,
                          nanoseconds);
    }

    bool inode_record::set_ctime_time(u64 seconds, u32 nanoseconds) {
        return write_time(inode_ctime_offset, inode_ctime_extra_offset, seconds,
                          nanoseconds);
    }

    bool inode_record::set_mtime_time(u64 seconds, u32 nanoseconds) {
        return write_time(inode_mtime_offset, inode_mtime_extra_offset, seconds,
                          nanoseconds);
    }

    bool inode_record::set_crtime_time(u64 seconds, u32 nanoseconds) {
        return write_time(inode_crtime_offset, inode_crtime_extra_offset, seconds,
                          nanoseconds);
    }

    u16 inode_record::links_count() const {
        return get16(0x1A);
    }

    void inode_record::set_links_count(u16 value) {
        set16(0x1A, value);
    }

    u64 inode_record::blocks() const {
        return static_cast<u64>(get32(0x1C)) | static_cast<u64>(get16(0x74)) << 32;
    }

    void inode_record::set_blocks(u64 value) {
        set32(0x1C, static_cast<u32>(value));
        set16(0x74, static_cast<u16>(value >> 32));
    }

    u32 inode_record::flags() const {
        return get32(0x20);
    }

    void inode_record::set_flags(u32 value) {
        set32(0x20, value);
    }

    u32 inode_record::osd1() const {
        return get32(0x24);
    }

    void inode_record::set_osd1(u32 value) {
        set32(0x24, value);
    }

    u32 inode_record::generation() const {
        return get32(0x64);
    }

    void inode_record::set_generation(u32 value) {
        set32(0x64, value);
    }

    u64 inode_record::file_acl() const {
        return static_cast<u64>(get32(0x68)) | static_cast<u64>(get16(0x76)) << 32;
    }

    void inode_record::set_file_acl(u64 value) {
        set32(0x68, static_cast<u32>(value));
        set16(0x76, static_cast<u16>(value >> 32));
    }

    u16 inode_record::extra_isize() const {
        return get16(inode_extra_isize_offset);
    }

    void inode_record::set_extra_isize(u16 value) {
        set16(inode_extra_isize_offset, value);
    }

    u32 inode_record::projid() const {
        return get32(0x9C);
    }

    void inode_record::set_projid(u32 value) {
        set32(0x9C, value);
    }

    u16 inode_record::checksum_lo() const {
        return get16(0x7C);
    }

    void inode_record::set_checksum_lo(u16 value) {
        set16(0x7C, value);
    }

    u16 inode_record::checksum_hi() const {
        return get16(0x82);
    }

    void inode_record::set_checksum_hi(u16 value) {
        set16(0x82, value);
    }

    u16 inode_record::get16(u32 offset) const {
        return load16(raw + offset);
    }

    void inode_record::set16(u32 offset, u16 value) {
        store16(raw + offset, value);
    }

    u32 inode_record::get32(u32 offset) const {
        return load32(raw + offset);
    }

    void inode_record::set32(u32 offset, u32 value) {
        store32(raw + offset, value);
    }

    volume::volume() {
        _cache = new (std::nothrow) block_cache_slot[block_cache_slots];

        cache_clear();
    }

    volume::~volume() {
        delete[] _cache;
    }

    void volume::cache_clear() {
        if (_cache == nullptr)
            return;

        for (u32 i = 0; i < block_cache_slots; ++i) {
            _cache[i].block = ~u64{0};
            _cache[i].dirty = false;
        }
    }

    namespace {
        u32 cache_set_index(u64 block) {
            u64 value = block * 0x9E3779B97F4A7C15ull;

            value ^= value >> 29;
            value *= 0xBF58476D1CE4E5B9ull;
            value ^= value >> 32;

            return static_cast<u32>(value) & (256u - 1);
        }

        u32 cache_base_index(u64 block) {
            return cache_set_index(block) * 2;
        }

        void copy_block_bytes(u8* destination, const u8* source, u32 size) {
            for (u32 i = 0; i < size; ++i) {
                destination[i] = source[i];
            }
        }
    } // namespace

    bool volume::cache_get(u64 block, void* output, u32 size) const {
        if (_cache == nullptr || _journal != nullptr ||
            size > sizeof(block_cache_slot::data))
            return false;

        const u32 base = cache_base_index(block);

        for (u32 way = 0; way < 2; ++way) {
            const block_cache_slot& slot = _cache[base + way];

            if (slot.block == block) {
                copy_block_bytes(static_cast<u8*>(output), slot.data, size);

                return true;
            }
        }

        return false;
    }

    void volume::cache_put(u64 block, const void* input, u32 size) {
        if (_cache == nullptr || _journal != nullptr ||
            size > sizeof(block_cache_slot::data))
            return;

        const u32 base   = cache_base_index(block);
        u32       target = ~u32{0};

        for (u32 way = 0; way < 2; ++way) {
            block_cache_slot& slot = _cache[base + way];

            if (slot.block == block)
                return;

            if (!slot.dirty && target == ~u32{0})
                target = base + way;
        }

        if (target == ~u32{0})
            return;

        block_cache_slot& slot = _cache[target];

        slot.block = block;
        slot.dirty = false;

        copy_block_bytes(slot.data, static_cast<const u8*>(input), size);
    }

    bool volume::cache_store_dirty(u64 block, const void* input, u32 size) {
        if (_cache == nullptr || _journal != nullptr ||
            size > sizeof(block_cache_slot::data))
            return false;

        const u32 base   = cache_base_index(block);
        u32       target = ~u32{0};

        for (u32 way = 0; way < 2; ++way) {
            block_cache_slot& slot = _cache[base + way];

            if (slot.block == block) {
                copy_block_bytes(slot.data, static_cast<const u8*>(input), size);

                slot.dirty = true;

                return true;
            }

            if (!slot.dirty && target == ~u32{0})
                target = base + way;
        }

        if (target == ~u32{0})
            return false;

        block_cache_slot& slot = _cache[target];

        slot.block = block;
        slot.dirty = true;

        copy_block_bytes(slot.data, static_cast<const u8*>(input), size);

        return true;
    }

    void volume::cache_patch_full(u64 block, const void* input, u32 size) {
        if (_cache == nullptr || _journal != nullptr ||
            size > sizeof(block_cache_slot::data))
            return;

        const u32 base = cache_base_index(block);

        for (u32 way = 0; way < 2; ++way) {
            block_cache_slot& slot = _cache[base + way];

            if (slot.block == block) {
                copy_block_bytes(slot.data, static_cast<const u8*>(input), size);

                return;
            }
        }
    }

    void volume::cache_patch_range(u64 offset, const void* input, usz length) {
        if (_cache == nullptr || _journal != nullptr || length == 0 ||
            offset > _io.size || length > _io.size - offset)
            return;

        const u32 size = block_size();

        if (size == 0 || size > sizeof(block_cache_slot::data))
            return;

        const auto* source = static_cast<const u8*>(input);

        u64 position      = offset;
        usz remaining     = length;
        usz source_offset = 0;

        while (remaining != 0) {
            const u64 block  = position / size;
            const u32 within = static_cast<u32>(position % size);
            const u32 room   = size - within;
            const usz amount = remaining < room ? remaining : room;
            const u32 base   = cache_base_index(block);

            for (u32 way = 0; way < 2; ++way) {
                block_cache_slot& slot = _cache[base + way];

                if (slot.block == block) {
                    copy_block_bytes(slot.data + within, source + source_offset,
                                     static_cast<u32>(amount));

                    break;
                }
            }

            position += amount;
            source_offset += amount;
            remaining -= amount;
        }
    }

    bool volume::flush_dirty_cache() {
        if (_cache == nullptr || _journal != nullptr)
            return true;

        const u32 size = block_size();

        if (size == 0 || size > sizeof(block_cache_slot::data))
            return false;

        for (u32 i = 0; i < block_cache_slots; ++i) {
            block_cache_slot& slot = _cache[i];

            if (slot.block == ~u64{0} || !slot.dirty)
                continue;

            u64 offset = 0;

            if (mul_overflow(slot.block, static_cast<u64>(size), offset))
                return false;

            if (!write_direct_bytes(offset, slot.data, size))
                return false;

            slot.dirty = false;
        }

        return true;
    }

    core::task<bool> volume::cache_modify_async(u64 offset, const void* buffer,
                                                usz length, core::cltoken token) {
        if (_cache == nullptr || _journal != nullptr || !_writeback || !_writable ||
            buffer == nullptr || length == 0)
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        const u32 size = block_size();

        if (size == 0 || size > sizeof(block_cache_slot::data))
            co_return false;

        const u32 within = static_cast<u32>(offset % size);

        if (length > size - within)
            co_return false;

        const u64 block  = offset / size;
        const u32 base   = cache_base_index(block);
        u32       target = ~u32{0};

        for (u32 way = 0; way < 2; ++way) {
            if (_cache[base + way].block == block) {
                target = base + way;

                break;
            }
        }

        if (target == ~u32{0}) {
            u8 temp[4096];

            if (!task_ok(co_await read_home_block_async(block, temp, token)))
                co_return false;

            for (u32 way = 0; way < 2; ++way) {
                if (_cache[base + way].block == block) {
                    target = base + way;

                    break;
                }
            }

            if (target == ~u32{0}) {
                for (u32 way = 0; way < 2; ++way) {
                    if (!_cache[base + way].dirty) {
                        target = base + way;

                        break;
                    }
                }

                if (target == ~u32{0})
                    co_return false;

                block_cache_slot& slot = _cache[target];

                slot.block = block;
                slot.dirty = false;

                copy_block_bytes(slot.data, temp, size);
            }
        }

        block_cache_slot& slot = _cache[target];

        copy_block_bytes(slot.data + within, static_cast<const u8*>(buffer),
                         static_cast<u32>(length));

        slot.dirty = true;

        co_return true;
    }

    bool volume::valid_sector_size(u32 size) const {
        return size >= sector_size_min && size <= sector_size_max &&
               is_power_of_two(size);
    }

    bool volume::reset_io(const device_io& io) {
        _io            = io;
        _sb            = superblock{};
        _journal       = nullptr;
        _hooks         = journal_hooks{};
        _writable      = false;
        _dirty         = false;
        _failed        = false;
        _metadata_csum = false;
        _checksum_seed = 0;
        _group_count   = 0;
        _mmp           = multi_mount_protection{};

        cache_clear();

        if (_io.read == nullptr || !valid_sector_size(_io.sector_size))
            return false;

        return _io.read != nullptr && valid_sector_size(_io.sector_size);
    }

    bool volume::validate_superblock(bool writable) {
        const u32 incompat = _sb.feature_incompat();
        const u32 ro       = _sb.feature_ro_compat();

        const u32 allowed_incompat =
            incompat_filetype | incompat_recover | incompat_extents | incompat_64bit |
            incompat_csum_seed | incompat_largedir | incompat_flex_bg |
            incompat_inline_data | incompat_meta_bg | incompat_mmp;
        const u32 allowed_ro = ro_sparse_super | ro_large_file | ro_huge_file |
                               ro_gdt_csum | ro_dir_nlink | ro_extra_isize | ro_quota |
                               ro_bigalloc | ro_metadata_csum | ro_project | ro_verity |
                               ro_orphan_present;

        if ((incompat & ~allowed_incompat) != 0)
            return false;

        if ((ro & ~allowed_ro) != 0 || (ro & ro_readonly) != 0)
            return false;

        if (((incompat & incompat_csum_seed) != 0 && (ro & ro_metadata_csum) == 0) ||
            ((ro & ro_gdt_csum) != 0 && (ro & ro_metadata_csum) == 0))
            return false;

        if ((ro & ro_metadata_csum) != 0 && _sb.checksum_type() != 1)
            return false;

        const u32 log_block_size = _sb.log_block_size();
        if (log_block_size > 6)
            return false;

        const u32 block_size_value = 1024u << log_block_size;

        if (block_size_value != 1024 && block_size_value != 2048 &&
            block_size_value != 4096)
            return false;

        if ((ro & ro_bigalloc) != 0) {
            if ((incompat & incompat_extents) == 0)
                return false;

            const u32 log_cluster_size = _sb.log_cluster_size();

            if (log_cluster_size < log_block_size ||
                log_cluster_size - log_block_size > 16)
                return false;

            const u32 ratio              = 1u << (log_cluster_size - log_block_size);
            const u32 clusters_per_group = _sb.clusters_per_group();

            if (clusters_per_group == 0 || _sb.blocks_per_group() % ratio != 0 ||
                clusters_per_group != _sb.blocks_per_group() / ratio)
                return false;
        }

        const u32 inode_size_value = _sb.inode_size();

        if (inode_size_value < 128 || inode_size_value > 512)
            return false;

        if (_sb.blocks_per_group() == 0 || _sb.inodes_per_group() == 0)
            return false;

        if (_sb.rev_level() != 1)
            return false;

        if (_sb.blocks_count() == 0 || _sb.inodes_count() == 0)
            return false;

        u32 descriptor_size = _sb.desc_size();
        if (descriptor_size == 0)
            descriptor_size = 32;

        if (descriptor_size < 32 || descriptor_size > 64)
            return false;

        if ((ro & ro_metadata_csum) != 0 && descriptor_size != 32 &&
            descriptor_size != 64)
            return false;

        if ((incompat & incompat_64bit) != 0 && descriptor_size < 64)
            return false;

        const u32 first_data_block_value = _sb.first_data_block();
        const u32 expected_first         = block_size_value == 1024 ? 1u : 0u;

        if (first_data_block_value != expected_first)
            return false;

        const u64 blocks = _sb.blocks_count();
        if (blocks <= first_data_block_value)
            return false;

        if ((incompat & incompat_mmp) != 0) {
            const u64 mmp_start = _sb.mmp_block();

            if (mmp_start < first_data_block_value || mmp_start >= blocks)
                return false;

            u64 mmp_end = 0;

            if (mul_overflow(mmp_start, static_cast<u64>(block_size_value), mmp_end) ||
                add_overflow(mmp_end, block_size_value, mmp_end) || mmp_end > _io.size)
                return false;
        }

        u64 group_bytes = 0;

        if (mul_overflow(_sb.blocks_per_group(), block_size_value, group_bytes))
            return false;

        u64 volume_bytes = 0;

        if (mul_overflow(blocks, static_cast<u64>(block_size_value), volume_bytes) ||
            volume_bytes > _io.size)
            return false;

        const u64 groups =
            (blocks - first_data_block_value + _sb.blocks_per_group() - 1) /
            _sb.blocks_per_group();

        if (groups == 0 || groups > group_count_limit)
            return false;

        const u64 descriptor_base = block_size_value == 1024 ? 2048u : block_size_value;
        const u32 descriptor_per_block = block_size_value / descriptor_size;

        if (descriptor_per_block == 0)
            return false;

        const u64 descriptor_blocks =
            (groups + descriptor_per_block - 1) / descriptor_per_block;
        if (descriptor_blocks == 0)
            return false;

        if ((incompat & incompat_meta_bg) != 0) {
            if (_sb.first_meta_bg() > descriptor_blocks)
                return false;

            for (u64 index = 0; index < descriptor_blocks; ++index) {
                const u64 group = index * static_cast<u64>(descriptor_per_block);
                const u64 block = descriptor_block(static_cast<u32>(group));
                u64       end   = 0;

                if (block >= blocks ||
                    mul_overflow(block, static_cast<u64>(block_size_value), end) ||
                    add_overflow(end, block_size_value, end) || end > _io.size)
                    return false;
            }
        }
        else {
            u64 last_descriptor = 0;
            u64 group_offset    = 0;

            if (mul_overflow(groups - 1, descriptor_size, group_offset) ||
                add_overflow(descriptor_base, group_offset, last_descriptor) ||
                add_overflow(last_descriptor, descriptor_size, last_descriptor) ||
                last_descriptor > _io.size)
                return false;
        }

        _group_count = static_cast<u32>(groups);

        if ((incompat & incompat_csum_seed) != 0)
            _checksum_seed = _sb.checksum_seed();
        else
            _checksum_seed = crc32c(~u32{0}, _sb.uuid(), 16);

        _metadata_csum = (ro & ro_metadata_csum) != 0;
        _writable      = writable && _io.write != nullptr;
        _dirty         = false;

        return true;
    }

    bool volume::open(const device_io& io, bool writable) {
        if (!reset_io(io))
            return false;

        if (!read_superblock())
            return false;

        return validate_superblock(writable);
    }

    core::task<bool> volume::open_async(const device_io& io, bool writable,
                                        core::cltoken token) {
        if (!reset_io(io))
            co_return false;

        if (!task_ok(co_await read_superblock_async(token)))
            co_return false;

        co_return validate_superblock(writable);
    }

    u32 volume::block_size() const {
        return 1024u << _sb.log_block_size();
    }

    u64 volume::blocks_count() const {
        return _sb.blocks_count();
    }

    u32 volume::inodes_count() const {
        return _sb.inodes_count();
    }

    u32 volume::inode_size() const {
        return _sb.inode_size();
    }

    u32 volume::blocks_per_group() const {
        return _sb.blocks_per_group();
    }

    u32 volume::inodes_per_group() const {
        return _sb.inodes_per_group();
    }

    u32 volume::group_count() const {
        return _group_count;
    }

    u32 volume::desc_size() const {
        const u32 stored = _sb.desc_size();

        return stored == 0 ? 32 : stored;
    }

    u32 volume::first_data_block() const {
        return _sb.first_data_block();
    }

    u32 volume::features() const {
        return _sb.feature_incompat();
    }

    u32 volume::feature_compat() const {
        return _sb.feature_compat();
    }

    u32 volume::feature_incompat() const {
        return _sb.feature_incompat();
    }

    u32 volume::feature_ro_compat() const {
        return _sb.feature_ro_compat();
    }

    u32 volume::checksum_seed() const {
        return _checksum_seed;
    }

    bool volume::metadata_csum() const {
        return _metadata_csum;
    }

    bool volume::has_journal() const {
        return (_sb.feature_compat() & compat_has_journal) != 0;
    }

    bool volume::has_bigalloc() const {
        return (_sb.feature_ro_compat() & ro_bigalloc) != 0;
    }

    bool volume::has_inline_data() const {
        return (_sb.feature_incompat() & incompat_inline_data) != 0;
    }

    bool volume::has_mmp() const {
        return (_sb.feature_incompat() & incompat_mmp) != 0;
    }

    u64 volume::mmp_block() const {
        return _sb.mmp_block();
    }

    bool volume::has_meta_bg() const {
        return (_sb.feature_incompat() & incompat_meta_bg) != 0;
    }

    u32 volume::first_meta_bg() const {
        return _sb.first_meta_bg();
    }

    bool volume::has_backup_super(u32 group) const {
        return has_backup_superblock(_sb, group);
    }

    u32 volume::cluster_ratio() const {
        const u32 log_block_size_value   = _sb.log_block_size();
        const u32 log_cluster_size_value = _sb.log_cluster_size();

        if (log_cluster_size_value < log_block_size_value ||
            log_cluster_size_value - log_block_size_value > 16)
            return 1;

        return 1u << (log_cluster_size_value - log_block_size_value);
    }

    u32 volume::allocation_unit() const {
        return has_bigalloc() ? cluster_ratio() : 1;
    }

    bool volume::has_extents_feature() const {
        return (_sb.feature_incompat() & incompat_extents) != 0;
    }

    bool volume::has_filetype_feature() const {
        return (_sb.feature_incompat() & incompat_filetype) != 0;
    }

    u32 volume::journal_inum() const {
        return _sb.journal_inum();
    }

    const u8* volume::journal_uuid() const {
        return _sb.journal_uuid();
    }

    bool volume::journal_clean() const {
        // INCOMPAT_RECOVER is set while the journal still holds transactions
        // that were not checkpointed; a later chunk replays it.
        return (_sb.feature_incompat() & incompat_recover) == 0;
    }

    bool volume::orphan_present() const {
        return (_sb.feature_ro_compat() & ro_orphan_present) != 0;
    }

    template <typename T>
    optional<T> volume::run_io(core::task<T> task) {
        constexpr u32 max_pumps = 50'000'000;

        if (!task.valid())
            return task.error() != error_t::enone ? optional<T>(task.error())
                                                  : optional<T>(error_t::eio);

        // A task suspended on a completion is resumed by that completion.  The
        // service pump drives it; resuming the task again here would step a
        // still-parked coroutine and break devices that need another attempt.
        task.resume();

        u32 pumps = 0;

        while (!task.done() && pumps < max_pumps) {
            if (_io.service != nullptr)
                _io.service(_io.context);

            arch::cpu::relax();

            ++pumps;
        }

        if (!task.done()) {
            // A device that never completes is fatal to the mount: fail-stop.
            // Move the suspended task to a deliberate heap grave so its frame
            // (and the parked request's completion handle) stays valid instead
            // of being destroyed from under the device.  This leak is
            // intentional and only happens on an already-dead device.
            auto* grave =
                new (std::nothrow) core::task<T>(static_cast<core::task<T>&&>(task));
            if (grave == nullptr)
                __builtin_trap();

            return error_t::etimedout;
        }

        if (task.failed())
            return task.error();

        return *task.value();
    }

    template optional<bool> volume::run_io<bool>(core::task<bool> task);

    core::task<bool> volume::read_sector_async(u64 aligned, u32 length, u8* scratch,
                                               core::cltoken token) {
        if (length == 0 || length > _io.sector_size || scratch == nullptr)
            co_return false;

        for (u32 i = 0; i < length; ++i) {
            scratch[i] = 0;
        }

        if (aligned >= _io.size)
            co_return false;

        const u64 available = _io.size - aligned;
        const u32 amount    = available < length ? static_cast<u32>(available) : length;

        if (amount != 0) {
            auto result = co_await _io.read(_io.context, scratch, amount, aligned, token);

            if (!result || result.value != static_cast<i64>(amount))
                co_return false;
        }

        co_return true;
    }

    bool volume::read_bytes(u64 offset, void* buffer, usz length) {
        auto result = run_io(read_bytes_async(offset, buffer, length, {}));

        return result && result.value;
    }

    core::task<bool> volume::read_bytes_async(u64 offset, void* buffer, usz length,
                                              core::cltoken token) {
        if (_io.read == nullptr || (buffer == nullptr && length != 0))
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        auto* output = static_cast<u8*>(buffer);

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 sector  = _io.sector_size;
            const u64 aligned = position & ~(sector - 1);
            const u32 within  = static_cast<u32>(position - aligned);

            if (within == 0) {
                // Contiguous sector-aligned run: one device request instead of
                // one round trip per sector.  sector_size_max is a multiple of
                // every accepted sector size, and a single block-sized transfer
                // stays within every block backend's maximum.
                usz chunk = remaining & ~(static_cast<usz>(sector) - 1);
                if (chunk > sector_size_max)
                    chunk = sector_size_max;

                if (chunk != 0) {
                    auto result = co_await _io.read(
                        _io.context, output, static_cast<u32>(chunk), position, token);

                    if (!result || result.value != static_cast<i64>(chunk))
                        co_return false;

                    output += chunk;
                    position += chunk;
                    remaining -= chunk;

                    continue;
                }
            }

            const u32 span   = static_cast<u32>(sector) - within;
            const usz amount = remaining < span ? remaining : span;
            u8        scratch[4096];

            if (!task_ok(co_await read_sector_async(aligned, static_cast<u32>(sector),
                                                    scratch, token)))
                co_return false;

            for (usz i = 0; i < amount; ++i) {
                output[i] = scratch[within + i];
            }

            output += amount;
            position += amount;
            remaining -= amount;
        }

        co_return true;
    }

    bool volume::write_bytes(u64 offset, const void* buffer, usz length) {
        if (_failed || _io.write == nullptr || (buffer == nullptr && length != 0))
            return false;

        if (offset > _io.size || length > _io.size - offset)
            return false;

        const bool journal_crashed =
            _hooks.crashed != nullptr && _hooks.crashed(_hooks.context);

        if (_journal != nullptr) {
            if (journal_crashed)
                return false;

            const u32 block_size_value = block_size();

            if (length == 0)
                return true;

            if (block_size_value == 0 || block_size_value > 4096)
                return false;

            const auto* source = static_cast<const u8*>(buffer);

            const u64 end   = offset + length;
            u64       block = offset / block_size_value;
            const u64 last  = (end - 1) / block_size_value;

            for (; block <= last; ++block) {
                u8        scratch[4096];
                const u64 start = block * static_cast<u64>(block_size_value);
                const u64 low   = offset > start ? offset : start;
                const u64 high =
                    end < start + block_size_value ? end : start + block_size_value;

                if (!read_block(block, scratch))
                    return false;

                for (u64 i = low; i < high; ++i) {
                    scratch[i - start] = source[i - offset];
                }

                if (!write_block(block, scratch))
                    return false;
            }

            return true;
        }

        if (_cache != nullptr && _writeback && _writable && length != 0 &&
            buffer != nullptr) {
            const u32 size = block_size();

            if (size != 0 && size <= sizeof(block_cache_slot::data)) {
                const u32 within = static_cast<u32>(offset % size);

                if ((within != 0 || length != size) && length <= size - within) {
                    auto result = run_io(cache_modify_async(offset, buffer, length, {}));

                    if (result && result.value)
                        return true;
                }
            }
        }

        return write_direct_bytes(offset, buffer, length);
    }

    core::task<bool> volume::write_bytes_async(u64 offset, const void* buffer, usz length,
                                               core::cltoken token) {
        if (_failed || _io.write == nullptr || (buffer == nullptr && length != 0))
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        const bool journal_crashed =
            _hooks.crashed != nullptr && _hooks.crashed(_hooks.context);

        if (_journal != nullptr) {
            if (journal_crashed)
                co_return false;

            const u32 block_size_value = block_size();

            if (length == 0)
                co_return true;

            if (block_size_value == 0 || block_size_value > 4096)
                co_return false;

            const auto* source = static_cast<const u8*>(buffer);

            const u64 end   = offset + length;
            u64       block = offset / block_size_value;
            const u64 last  = (end - 1) / block_size_value;

            for (; block <= last; ++block) {
                u8        scratch[4096];
                const u64 start = block * static_cast<u64>(block_size_value);
                const u64 low   = offset > start ? offset : start;
                const u64 high =
                    end < start + block_size_value ? end : start + block_size_value;

                if (!task_ok(co_await read_block_async(block, scratch, token)))
                    co_return false;

                for (u64 i = low; i < high; ++i) {
                    scratch[i - start] = source[i - offset];
                }

                if (!task_ok(co_await write_block_async(block, scratch, token)))
                    co_return false;
            }

            co_return true;
        }

        if (_cache != nullptr && _writeback && _writable && length != 0 &&
            buffer != nullptr) {
            const u32 size = block_size();

            if (size != 0 && size <= sizeof(block_cache_slot::data)) {
                const u32 within = static_cast<u32>(offset % size);

                if ((within != 0 || length != size) && length <= size - within) {
                    if (task_ok(
                            co_await cache_modify_async(offset, buffer, length, token)))
                        co_return true;
                }
            }
        }

        auto result = co_await write_direct_bytes_async(offset, buffer, length, token);

        co_return result&& result.value;
    }

    bool volume::write_direct_bytes(u64 offset, const void* buffer, usz length) {
        auto result = run_io(write_direct_bytes_async(offset, buffer, length, {}));

        return result && result.value;
    }

    core::task<bool> volume::write_direct_bytes_async(u64 offset, const void* buffer,
                                                      usz length, core::cltoken token) {
        if (_failed)
            co_return false;

        if (_io.write == nullptr || (buffer == nullptr && length != 0))
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        if (_hooks.crashed != nullptr && _hooks.crashed(_hooks.context))
            co_return false;

        const auto* input  = static_cast<const u8*>(buffer);
        const auto* source = input;

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 sector  = _io.sector_size;
            const u64 aligned = position & ~(sector - 1);
            const u32 within  = static_cast<u32>(position - aligned);

            if (within == 0) {
                // Contiguous sector-aligned run: one device request instead of
                // one round trip per sector.  sector_size_max is a multiple of
                // every accepted sector size, and a single block-sized transfer
                // stays within every block backend's maximum.
                usz chunk = remaining & ~(static_cast<usz>(sector) - 1);
                if (chunk > sector_size_max)
                    chunk = sector_size_max;

                if (chunk != 0) {
                    auto result = co_await _io.write(
                        _io.context, input, static_cast<u32>(chunk), position, token);

                    if (!result || result.value != static_cast<i64>(chunk)) {
                        _failed = true;

                        co_return false;
                    }

                    input += chunk;
                    position += chunk;
                    remaining -= chunk;

                    continue;
                }
            }

            const u32 span       = static_cast<u32>(sector) - within;
            const usz amount     = remaining < span ? remaining : span;
            u64       sector_end = 0;

            if (add_overflow(aligned, sector, sector_end) || sector_end > _io.size)
                co_return false;

            u8 scratch[4096];

            if (!task_ok(co_await read_sector_async(aligned, static_cast<u32>(sector),
                                                    scratch, token))) {
                _failed = true;

                co_return false;
            }

            copy_bytes(scratch + within, input, amount);

            auto result = co_await _io.write(_io.context, scratch,
                                             static_cast<u32>(sector), aligned, token);

            if (!result || result.value != static_cast<i64>(sector)) {
                _failed = true;

                co_return false;
            }

            input += amount;
            position += amount;
            remaining -= amount;
        }

        cache_patch_range(offset, source, length);

        co_return true;
    }

    bool volume::read_block(u64 block, void* output) {
        if (_hooks.active != nullptr && _hooks.active(_hooks.context) &&
            _hooks.has_staged != nullptr && _hooks.has_staged(_hooks.context, block))
            return _hooks.read_staged(_hooks.context, *this, block, output);

        return read_home_block(block, output);
    }

    bool volume::write_block(u64 block, const void* input) {
        if (_failed)
            return false;

        if (_journal != nullptr) {
            if (_hooks.crashed != nullptr && _hooks.crashed(_hooks.context))
                return false;

            return _hooks.stage(_hooks.context, *this, block, input);
        }

        const u32 size = block_size();

        if (_cache != nullptr && _writeback && _writable && input != nullptr &&
            block < _sb.blocks_count() && size != 0 &&
            size <= sizeof(block_cache_slot::data) &&
            cache_store_dirty(block, input, size)) {
            count_written_block();

            return true;
        }

        return write_home_block(block, input);
    }

    bool volume::read_home_block(u64 block, void* output) {
        if (block >= _sb.blocks_count())
            return false;

        const u32 size = block_size();

        if (cache_get(block, output, size))
            return true;

        u64 offset = 0;

        if (mul_overflow(block, size, offset))
            return false;

        if (!read_bytes(offset, output, size))
            return false;

        cache_put(block, output, size);

        return true;
    }

    bool volume::read_home_block_uncached(u64 block, void* output) {
        if (block >= _sb.blocks_count())
            return false;

        const u32 size   = block_size();
        u64       offset = 0;

        if (mul_overflow(block, size, offset))
            return false;

        return read_bytes(offset, output, size);
    }

    bool volume::write_home_block(u64 block, const void* input) {
        if (_failed || !_writable || block >= _sb.blocks_count())
            return false;

        u64 offset = 0;

        if (mul_overflow(block, block_size(), offset))
            return false;

        if (!write_direct_bytes(offset, input, block_size())) {
            _failed = true;

            return false;
        }

        count_written_block();

        return true;
    }

    core::task<bool> volume::read_home_block_uncached_async(u64 block, void* output,
                                                            core::cltoken token) {
        if (block >= _sb.blocks_count())
            co_return false;

        const u32 size   = block_size();
        u64       offset = 0;

        if (mul_overflow(block, size, offset))
            co_return false;

        auto result = co_await read_bytes_async(offset, output, size, token);

        co_return task_ok(result);
    }

    core::task<bool> volume::write_home_block_async(u64 block, const void* input,
                                                    core::cltoken token) {
        if (_failed || !_writable || block >= _sb.blocks_count())
            co_return false;

        u64 offset = 0;

        if (mul_overflow(block, block_size(), offset))
            co_return false;

        auto result =
            co_await write_direct_bytes_async(offset, input, block_size(), token);

        if (!task_ok(result)) {
            _failed = true;

            co_return false;
        }

        count_written_block();

        co_return true;
    }

    core::task<bool> volume::read_blocks_async(const u64* blocks, u8* output, u32 count,
                                               core::cltoken token) {
        // Bound each device batch: the seam's batched request is as wide as
        // this window, and the entries fit on the coroutine frame.
        constexpr u32 window = 16;

        if (count == 0)
            co_return true;

        if (blocks == nullptr || output == nullptr)
            co_return false;

        const u32 size = block_size();
        if (size == 0)
            co_return false;

        const u32 max_entry_bytes = _io.max_transfer >= size ? _io.max_transfer : size;

        bool staged = false;

        if (_hooks.active != nullptr && _hooks.has_staged != nullptr &&
            _hooks.active(_hooks.context)) {
            for (u32 i = 0; i < count; ++i) {
                if (_hooks.has_staged(_hooks.context, blocks[i])) {
                    staged = true;

                    break;
                }
            }
        }

        if (_io.read_batch == nullptr || staged) {
            for (u32 i = 0; i < count; ++i) {
                if (!task_ok(co_await read_block_async(
                        blocks[i], output + static_cast<usz>(i) * size, token)))
                    co_return false;
            }

            co_return true;
        }

        const u32 max_run = max_entry_bytes / size;

        u32 base = 0;

        while (base < count) {
            io_scatter entries[window]{};

            u64 bytes       = 0;
            u32 entry_count = 0;
            u32 i           = base;

            while (i < count && entry_count < window) {
                u64 offset = 0;

                if (blocks[i] >= _sb.blocks_count() ||
                    mul_overflow(blocks[i], static_cast<u64>(size), offset))
                    co_return false;

                u32 run = 1;

                while (run < max_run && i + run < count &&
                       blocks[i + run] == blocks[i] + run) {
                    if (blocks[i + run] >= _sb.blocks_count())
                        co_return false;

                    ++run;
                }

                const u32 length = run * size;

                entries[entry_count++] = {output + static_cast<usz>(i) * size, length,
                                          offset};
                bytes += length;
                i += run;
            }

            auto result =
                co_await _io.read_batch(_io.context, entries, entry_count, token);

            if (!result || result.value != static_cast<i64>(bytes))
                co_return false;

            base = i;
        }

        co_return true;
    }

    core::task<bool> volume::write_home_blocks_async(const u64* blocks, const u8* input,
                                                     u32 count, core::cltoken token) {
        constexpr u32 window = 16;

        if (count == 0)
            co_return true;

        if (blocks == nullptr || input == nullptr || _failed || !_writable)
            co_return false;

        const u32 size = block_size();
        if (size == 0)
            co_return false;

        const u32 max_entry_bytes = _io.max_transfer >= size ? _io.max_transfer : size;

        if (_io.write_batch == nullptr) {
            for (u32 i = 0; i < count; ++i) {
                if (!task_ok(co_await write_home_block_async(
                        blocks[i], input + static_cast<usz>(i) * size, token)))
                    co_return false;
            }

            co_return true;
        }

        const u32 max_run = max_entry_bytes / size;

        u32 base = 0;

        while (base < count) {
            io_scatter entries[window]{};

            u64 bytes       = 0;
            u32 entry_count = 0;
            u32 i           = base;

            while (i < count && entry_count < window) {
                if (blocks[i] >= _sb.blocks_count())
                    co_return false;

                u64 offset = 0;

                if (mul_overflow(blocks[i], static_cast<u64>(size), offset))
                    co_return false;

                u32 run = 1;

                while (run < max_run && i + run < count &&
                       blocks[i + run] == blocks[i] + run) {
                    if (blocks[i + run] >= _sb.blocks_count())
                        co_return false;

                    ++run;
                }

                const u32 length = run * size;

                entries[entry_count++] = {
                    const_cast<u8*>(input + static_cast<usz>(i) * size), length, offset};
                bytes += length;
                i += run;
            }

            auto result =
                co_await _io.write_batch(_io.context, entries, entry_count, token);

            if (!result || result.value != static_cast<i64>(bytes)) {
                _failed = true;

                co_return false;
            }

            for (u32 count_index = base; count_index < i; ++count_index) {
                cache_patch_full(blocks[count_index],
                                 input + static_cast<usz>(count_index) * size, size);
                count_written_block();
            }

            base = i;
        }

        co_return true;
    }

    bool volume::read_blocks(const u64* blocks, u8* output, u32 count) {
        auto result = run_io(read_blocks_async(blocks, output, count, {}));

        return result && result.value;
    }

    bool volume::write_home_blocks(const u64* blocks, const u8* input, u32 count) {
        auto result = run_io(write_home_blocks_async(blocks, input, count, {}));

        return result && result.value;
    }

    core::task<bool> volume::write_superblock_home_async(core::cltoken token) {
        if (!_writable)
            co_return false;

        _sb.compute_checksum();

        auto result = co_await write_direct_bytes_async(superblock_block, _sb.raw,
                                                        sizeof _sb.raw, token);

        if (!task_ok(result))
            co_return false;

        _dirty = false;

        co_return true;
    }

    core::task<bool> volume::write_block_async(u64 block, const void* input,
                                               core::cltoken token) {
        if (_failed)
            co_return false;

        if (_journal != nullptr) {
            if (_hooks.crashed != nullptr && _hooks.crashed(_hooks.context))
                co_return false;

            co_return task_ok(co_await _journal->stage_async(*this, block, input, token));
        }

        const u32 size = block_size();

        if (_cache != nullptr && _writeback && _writable && input != nullptr &&
            block < _sb.blocks_count() && size != 0 &&
            size <= sizeof(block_cache_slot::data) &&
            cache_store_dirty(block, input, size)) {
            count_written_block();

            co_return true;
        }

        auto result = co_await write_home_block_async(block, input, token);

        co_return task_ok(result);
    }

    void volume::count_written_block() {
        _sb.add_kbytes_written(block_size() / 1024);

        _dirty = true;
    }

    bool volume::write_data_block(u64 block, const void* input) {
        if (_failed)
            return false;

        if (_hooks.crashed != nullptr && _hooks.crashed(_hooks.context))
            return false;

        return write_home_block(block, input);
    }

    bool volume::journaling() const {
        return _journal != nullptr && _hooks.active != nullptr &&
               _hooks.active(_hooks.context);
    }

    bool volume::commit() {
        if (_failed)
            return false;

        if (_hooks.active != nullptr && _hooks.active(_hooks.context)) {
            if (_dirty && !write_superblock())
                return false;

            if (!_hooks.commit(_hooks.context, *this)) {
                _failed = true;

                return false;
            }

            (void) _mmp.refresh(*this);

            return true;
        }

        if (_journal == nullptr && !flush_dirty_cache())
            return false;

        if (_dirty && !write_superblock_home())
            return false;

        (void) _mmp.refresh(*this);

        return true;
    }

    bool volume::acquire_mmp(multi_mount_protection::clock_fn clock) {
        _mmp.set_clock(clock);

        return _mmp.acquire(*this);
    }

    bool volume::refresh_mmp() {
        return _mmp.refresh(*this);
    }

    bool volume::release_mmp() {
        return _mmp.release(*this);
    }

    void volume::set_mmp_clock(multi_mount_protection::clock_fn clock) {
        _mmp.set_clock(clock);
    }

    core::task<bool> volume::write_superblock_async(core::cltoken token) {
        if (!_writable)
            co_return false;

        _sb.compute_checksum();

        auto result =
            co_await write_bytes_async(superblock_block, _sb.raw, sizeof _sb.raw, token);

        if (!task_ok(result))
            co_return false;

        _dirty = false;

        co_return true;
    }

    core::task<bool> volume::commit_async(core::cltoken token) {
        if (_failed)
            co_return false;

        if (_hooks.active != nullptr && _hooks.active(_hooks.context)) {
            if (_dirty && !task_ok(co_await write_superblock_async(token)))
                co_return false;

            if (_journal == nullptr ||
                !task_ok(co_await _journal->commit_async(*this, token))) {
                _failed = true;

                co_return false;
            }

            (void) _mmp.refresh(*this);

            co_return true;
        }

        if (_dirty && !task_ok(co_await write_superblock_home_async(token)))
            co_return false;

        co_return true;
    }

    core::task<bool> volume::abort_transaction_async(core::cltoken token) {
        if (_journal == nullptr)
            co_return true;

        auto result = co_await _journal->abort_operation_async(*this, token);

        co_return task_ok(result);
    }

    bool volume::abort_transaction() {
        if (_journal == nullptr)
            return true;

        return _journal->abort_operation(*this);
    }

    void volume::finish_operation() {
        if (_journal != nullptr)
            _journal->finish_operation();
    }

    bool volume::should_commit_after_operation() const {
        if (_journal == nullptr)
            return false;

        if (!_journal->active())
            return true;

        return _journal->needs_commit();
    }

    u64 volume::descriptor_block(u32 group) const {
        const u32 per_block = block_size() / desc_size();
        const u32 index     = group / per_block;

        if (has_meta_bg() && index >= first_meta_bg()) {
            const u64 meta_group = static_cast<u64>(index) * per_block;
            const u64 base =
                static_cast<u64>(first_data_block()) + meta_group * blocks_per_group();

            return base + (has_backup_super(static_cast<u32>(meta_group)) ? 1u : 0u);
        }

        return static_cast<u64>(first_data_block()) + 1 + index;
    }

    u32 volume::descriptor_offset(u32 group) const {
        const u32 per_block = block_size() / desc_size();

        return (group % per_block) * desc_size();
    }

    bool volume::read_group(u32 group, group_descriptor& result) {
        if (group >= _group_count)
            return false;

        const u64 block  = descriptor_block(group);
        const u32 within = descriptor_offset(group);
        const u32 size   = desc_size();
        u8        bytes[4096];
        u8        raw[64]{};

        if (size > sizeof raw || within + size > block_size() ||
            block >= _sb.blocks_count() || !read_block(block, bytes))
            return false;

        for (u32 i = 0; i < size; ++i) {
            raw[i] = bytes[within + i];
        }

        if (!result.parse(raw))
            return false;

        if ((_sb.feature_ro_compat() & (ro_gdt_csum | ro_metadata_csum)) != 0 &&
            !result.verify_checksum(group, _checksum_seed, size))
            return false;

        return true;
    }

    bool volume::write_group(u32 group, group_descriptor& value) {
        if (!_writable || group >= _group_count || desc_size() > sizeof value.raw)
            return false;

        const u64 block  = descriptor_block(group);
        const u32 within = descriptor_offset(group);
        const u32 size   = desc_size();

        if (block >= _sb.blocks_count() || within + size > block_size())
            return false;

        if ((_sb.feature_ro_compat() & (ro_gdt_csum | ro_metadata_csum)) != 0)
            value.compute_checksum(group, _checksum_seed, size);

        return write_bytes(block * block_size() + within, value.raw, size);
    }

    core::task<bool> volume::write_group_async(u32 group, group_descriptor& value,
                                               core::cltoken token) {
        if (!_writable || group >= _group_count || desc_size() > sizeof value.raw)
            co_return false;

        const u64 block  = descriptor_block(group);
        const u32 within = descriptor_offset(group);
        const u32 size   = desc_size();

        if (block >= _sb.blocks_count() || within + size > block_size())
            co_return false;

        if ((_sb.feature_ro_compat() & (ro_gdt_csum | ro_metadata_csum)) != 0)
            value.compute_checksum(group, _checksum_seed, size);

        auto result = co_await write_bytes_async(block * block_size() + within, value.raw,
                                                 size, token);

        co_return task_ok(result);
    }

    core::task<bool> volume::write_inode_async(inode_record& value, core::cltoken token) {
        if (!_writable || value.number == 0 || value.number > _sb.inodes_count())
            co_return false;

        if (value.inode_size != _sb.inode_size())
            co_return false;

        const u32 group = (value.number - 1) / _sb.inodes_per_group();
        const u32 index = (value.number - 1) % _sb.inodes_per_group();

        group_descriptor descriptor;

        if (!task_ok(co_await read_group_async(group, descriptor, token)))
            co_return false;

        const u64 table = descriptor.inode_table();

        if (table == 0 || table >= _sb.blocks_count())
            co_return false;

        u64 table_offset = 0;
        u64 index_offset = 0;

        if (mul_overflow(table, block_size(), table_offset) ||
            mul_overflow(index, _sb.inode_size(), index_offset) ||
            add_overflow(table_offset, index_offset, table_offset))
            co_return false;

        if (_metadata_csum)
            value.compute_checksum(_checksum_seed);

        auto result =
            co_await write_bytes_async(table_offset, value.raw, value.inode_size, token);

        co_return task_ok(result);
    }

    bool volume::read_inode(u32 number, inode_record& result, bool verify) {
        if (number == 0 || number > _sb.inodes_count())
            return false;

        const u32 group = (number - 1) / _sb.inodes_per_group();
        const u32 index = (number - 1) % _sb.inodes_per_group();

        group_descriptor descriptor;

        if (!read_group(group, descriptor))
            return false;

        const u64 table = descriptor.inode_table();

        if (table == 0 || table >= _sb.blocks_count())
            return false;

        u64 table_offset = 0;
        u64 index_offset = 0;

        if (mul_overflow(table, block_size(), table_offset) ||
            mul_overflow(index, _sb.inode_size(), index_offset) ||
            add_overflow(table_offset, index_offset, table_offset))
            return false;

        u8        raw[512]{};
        const u64 block  = table_offset / block_size();
        const u32 within = static_cast<u32>(table_offset % block_size());

        if (_sb.inode_size() > sizeof raw || within + _sb.inode_size() > block_size())
            return false;

        u8 bytes[4096];

        if (!read_block(block, bytes))
            return false;

        for (u32 i = 0; i < _sb.inode_size(); ++i) {
            raw[i] = bytes[within + i];
        }

        if (!result.parse(raw, _sb.inode_size(), number))
            return false;

        if (verify && _metadata_csum && !result.verify_checksum(_checksum_seed))
            return false;

        return true;
    }

    core::task<bool> volume::read_home_block_async(u64 block, void* output,
                                                   core::cltoken token) {
        if (block >= _sb.blocks_count())
            co_return false;

        const u32 size = block_size();

        if (cache_get(block, output, size))
            co_return true;

        u64 offset = 0;

        if (mul_overflow(block, size, offset))
            co_return false;

        if (!task_ok(co_await read_bytes_async(offset, output, size, token)))
            co_return false;

        cache_put(block, output, size);

        co_return true;
    }

    core::task<bool> volume::read_block_async(u64 block, void* output,
                                              core::cltoken token) {
        if (_hooks.active != nullptr && _hooks.active(_hooks.context) &&
            _hooks.has_staged != nullptr && _hooks.has_staged(_hooks.context, block))
            co_return _hooks.read_staged(_hooks.context, *this, block, output);

        auto result = co_await read_home_block_async(block, output, token);

        co_return task_ok(result);
    }

    core::task<bool> volume::read_group_async(u32 group, group_descriptor& result,
                                              core::cltoken token) {
        if (group >= _group_count)
            co_return false;

        const u64 block  = descriptor_block(group);
        const u32 within = descriptor_offset(group);
        const u32 size   = desc_size();
        u8        bytes[4096];
        u8        raw[64]{};

        if (size > sizeof raw || within + size > block_size() ||
            block >= _sb.blocks_count())
            co_return false;

        if (!task_ok(co_await read_block_async(block, bytes, token)))
            co_return false;

        for (u32 i = 0; i < size; ++i) {
            raw[i] = bytes[within + i];
        }

        if (!result.parse(raw))
            co_return false;

        if ((_sb.feature_ro_compat() & (ro_gdt_csum | ro_metadata_csum)) != 0 &&
            !result.verify_checksum(group, _checksum_seed, size))
            co_return false;

        co_return true;
    }

    core::task<bool> volume::read_inode_async(u32 number, inode_record& result,
                                              bool verify, core::cltoken token) {
        if (number == 0 || number > _sb.inodes_count())
            co_return false;

        const u32 group = (number - 1) / _sb.inodes_per_group();
        const u32 index = (number - 1) % _sb.inodes_per_group();

        group_descriptor descriptor;

        if (!task_ok(co_await read_group_async(group, descriptor, token)))
            co_return false;

        const u64 table = descriptor.inode_table();

        if (table == 0 || table >= _sb.blocks_count())
            co_return false;

        u64 table_offset = 0;
        u64 index_offset = 0;

        if (mul_overflow(table, block_size(), table_offset) ||
            mul_overflow(index, _sb.inode_size(), index_offset) ||
            add_overflow(table_offset, index_offset, table_offset))
            co_return false;

        u8        raw[512]{};
        const u64 block  = table_offset / block_size();
        const u32 within = static_cast<u32>(table_offset % block_size());

        if (_sb.inode_size() > sizeof raw || within + _sb.inode_size() > block_size())
            co_return false;

        u8 bytes[4096];

        if (!task_ok(co_await read_block_async(block, bytes, token)))
            co_return false;

        for (u32 i = 0; i < _sb.inode_size(); ++i) {
            raw[i] = bytes[within + i];
        }

        if (!result.parse(raw, _sb.inode_size(), number))
            co_return false;

        if (verify && _metadata_csum && !result.verify_checksum(_checksum_seed))
            co_return false;

        co_return true;
    }

    bool volume::write_inode(inode_record& value) {
        if (!_writable || value.number == 0 || value.number > _sb.inodes_count())
            return false;

        if (value.inode_size != _sb.inode_size())
            return false;

        const u32 group = (value.number - 1) / _sb.inodes_per_group();
        const u32 index = (value.number - 1) % _sb.inodes_per_group();

        group_descriptor descriptor;

        if (!read_group(group, descriptor))
            return false;

        const u64 table = descriptor.inode_table();

        if (table == 0 || table >= _sb.blocks_count())
            return false;

        u64 table_offset = 0;
        u64 index_offset = 0;

        if (mul_overflow(table, block_size(), table_offset) ||
            mul_overflow(index, _sb.inode_size(), index_offset) ||
            add_overflow(table_offset, index_offset, table_offset))
            return false;

        if (_metadata_csum)
            value.compute_checksum(_checksum_seed);

        return write_bytes(table_offset, value.raw, value.inode_size);
    }

    bool volume::read_superblock() {
        u8 raw[1024]{};

        if (!read_bytes(superblock_block, raw, sizeof raw))
            return false;

        superblock parsed;

        if (!parsed.parse(raw))
            return false;

        if ((parsed.feature_ro_compat() & ro_metadata_csum) != 0 &&
            !parsed.verify_checksum())
            return false;

        _sb = parsed;

        return true;
    }

    core::task<bool> volume::read_superblock_async(core::cltoken token) {
        u8 raw[1024]{};

        if (!task_ok(co_await read_bytes_async(superblock_block, raw, sizeof raw, token)))
            co_return false;

        superblock parsed;

        if (!parsed.parse(raw))
            co_return false;

        if ((parsed.feature_ro_compat() & ro_metadata_csum) != 0 &&
            !parsed.verify_checksum())
            co_return false;

        _sb = parsed;

        co_return true;
    }

    bool volume::write_superblock() {
        return write_superblock_impl(false);
    }

    bool volume::write_superblock_home() {
        return write_superblock_impl(true);
    }

    bool volume::write_superblock_impl(bool direct) {
        if (!_writable)
            return false;

        _sb.compute_checksum();

        const bool written =
            direct ? write_direct_bytes(superblock_block, _sb.raw, sizeof _sb.raw)
                   : write_bytes(superblock_block, _sb.raw, sizeof _sb.raw);
        if (!written)
            return false;

        _dirty = false;

        return true;
    }

    bool volume::sync() {
        if (_failed)
            return false;

        if (!commit())
            return false;

        return _dirty ? write_superblock() : true;
    }

    void volume::mark_superblock_dirty() {
        _dirty = true;
    }

    bool volume::superblock_dirty() const {
        return _dirty;
    }

    void volume::restore_superblock(const superblock& value) {
        _sb    = value;
        _dirty = false;
    }

    bool volume::read_thunk(void* context, u64 offset, void* buffer, usz length) {
        if (context == nullptr)
            return false;

        return static_cast<volume*>(context)->read_bytes(offset, buffer, length);
    }

    bool volume::write_thunk(void* context, u64 offset, const void* buffer, usz length) {
        if (context == nullptr)
            return false;

        return static_cast<volume*>(context)->write_bytes(offset, buffer, length);
    }

    bool multi_mount_protection::write(volume& target, u32 sequence, u64 time) {
        const u32 block_size = target.block_size();

        if (block_size < mmp_checksum_offset + 4 || block_size > sector_size_max)
            return false;

        u8 block[sector_size_max]{};

        mmp_encode(block, block_size, sequence, time, _interval, "astia", "ext4",
                   target.checksum_seed(), target.metadata_csum());

        return target.write_home_block(target.mmp_block(), block);
    }

    bool multi_mount_protection::now(u64& seconds) const {
        u64 nsec = 0;

        seconds = 0;

        return _clock != nullptr && _clock(seconds, nsec);
    }

    bool multi_mount_protection::acquire(volume& target) {
        if (_acquired)
            return true;

        if (!target.writable() || !target.has_mmp())
            return false;

        const u32 block_size = target.block_size();

        if (block_size < mmp_checksum_offset + 4 || block_size > sector_size_max)
            return false;

        u8 block[sector_size_max]{};

        if (!target.read_home_block(target.mmp_block(), block) ||
            !mmp_valid(block, block_size, target.checksum_seed(), target.metadata_csum()))
            return false;

        const u32  sequence = load32(block + 4);
        const u64  time     = load64(block + 8);
        const u16  interval = load16(block + mmp_interval_offset);
        u64        current  = 0;
        const bool have_now = now(current);

        if (mmp_writer_active(sequence, time, interval, current, have_now))
            return false;

        const u16 update = target.sb().mmp_update_interval();

        _interval = update == 0 ? mmp_default_interval : update;
        _sequence = next_mmp_sequence(sequence);

        if (!write(target, _sequence, have_now ? current : 0))
            return false;

        _last_write = have_now ? current : 0;
        _acquired   = true;

        return true;
    }

    bool multi_mount_protection::refresh(volume& target) {
        if (!_acquired)
            return true;

        // There is no idle timer: the module owns no scheduler timer, so a
        // heartbeat can only ride on filesystem activity.  Every successful
        // commit/sync rewrites the block once half the check interval has
        // elapsed; that is the bounded refresh this mount can promise.
        u64       current = 0;
        const u64 due     = _interval / 2 > 1 ? _interval / 2 : 1;

        if (!now(current))
            return true;

        if (current < _last_write || current - _last_write < due)
            return true;

        const u32 sequence = next_mmp_sequence(_sequence);

        if (!write(target, sequence, current))
            return false;

        _sequence   = sequence;
        _last_write = current;

        return true;
    }

    bool multi_mount_protection::release(volume& target) {
        if (!_acquired)
            return true;

        u64        current  = 0;
        const bool have_now = now(current);
        const bool written  = write(target, mmp_seq_clean, have_now ? current : 0);

        _acquired = false;

        return written;
    }
} // namespace astia::ext4
