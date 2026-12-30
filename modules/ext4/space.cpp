#include "space.hpp"

#include <astia/fs/types.hpp>

#include "task_result.hpp"

namespace astia::ext4 {
    namespace {
        bool bit_test(const u8* bitmap, u32 index) {
            return (bitmap[index / 8] & static_cast<u8>(1u << (index % 8))) != 0;
        }

        void bit_assign(u8* bitmap, u32 index, bool value) {
            const u8 mask = static_cast<u8>(1u << (index % 8));

            if (value)
                bitmap[index / 8] = static_cast<u8>(bitmap[index / 8] | mask);
            else
                bitmap[index / 8] = static_cast<u8>(bitmap[index / 8] & ~mask);
        }

        u16 mode_for(node_type_sync type) {
            switch (type) {
            case node_type_sync::fifo:
                return 0x1000;
            case node_type_sync::character:
                return 0x2000;
            case node_type_sync::directory:
                return 0x4000;
            case node_type_sync::block:
                return 0x6000;
            case node_type_sync::regular:
                return 0x8000;
            case node_type_sync::symlink:
                return 0xA000;
            case node_type_sync::socket:
                return 0xC000;
            default:
                return 0;
            }
        }

        /// Bits in one group's block bitmap: clusters on a bigalloc volume,
        /// plain blocks otherwise.
        u32 bitmap_bit_count(const volume& v) {
            return v.blocks_per_group() / v.allocation_unit();
        }

        void refresh_block_bitmap_checksum(volume& v, group_descriptor& descriptor,
                                           const u8* bitmap) {
            if (!v.metadata_csum())
                return;

            const u32 value = group_descriptor::block_bitmap_checksum(
                v.checksum_seed(), bitmap, bitmap_bit_count(v) / 8);

            descriptor.set_block_bitmap_csum_lo(static_cast<u16>(value));

            if (v.desc_size() >= 64)
                descriptor.set_block_bitmap_csum_hi(static_cast<u16>(value >> 16));
        }

        void refresh_inode_bitmap_checksum(volume& v, group_descriptor& descriptor,
                                           const u8* bitmap) {
            if (!v.metadata_csum())
                return;

            const u32 value = group_descriptor::inode_bitmap_checksum(
                v.checksum_seed(), bitmap, v.inodes_per_group() / 8);

            descriptor.set_inode_bitmap_csum_lo(static_cast<u16>(value));

            if (v.desc_size() >= 64)
                descriptor.set_inode_bitmap_csum_hi(static_cast<u16>(value >> 16));
        }

        bool verify_block_bitmap_checksum(const volume&           v,
                                          const group_descriptor& descriptor,
                                          const u8*               bitmap) {
            if (!v.metadata_csum())
                return true;

            const u32 value = group_descriptor::block_bitmap_checksum(
                v.checksum_seed(), bitmap, bitmap_bit_count(v) / 8);

            if (static_cast<u16>(value) != descriptor.block_bitmap_csum_lo())
                return false;

            return v.desc_size() < 64 ||
                   static_cast<u16>(value >> 16) == descriptor.block_bitmap_csum_hi();
        }

        bool verify_inode_bitmap_checksum(const volume&           v,
                                          const group_descriptor& descriptor,
                                          const u8*               bitmap) {
            if (!v.metadata_csum())
                return true;

            const u32 value = group_descriptor::inode_bitmap_checksum(
                v.checksum_seed(), bitmap, v.inodes_per_group() / 8);

            if (static_cast<u16>(value) != descriptor.inode_bitmap_csum_lo())
                return false;

            return v.desc_size() < 64 ||
                   static_cast<u16>(value >> 16) == descriptor.inode_bitmap_csum_hi();
        }

        void refresh_itable_unused(volume& v, group_descriptor& descriptor,
                                   const u8* bitmap) {
            if ((v.feature_ro_compat() & (ro_gdt_csum | ro_metadata_csum)) == 0)
                return;

            const u32 per_group = v.inodes_per_group();
            u32       used      = per_group;

            for (u32 index = per_group; index != 0; --index) {
                if (bit_test(bitmap, index - 1)) {
                    used = index - 1;

                    break;
                }
            }

            const u32 unused = used == per_group ? per_group : per_group - used - 1;

            descriptor.set_itable_unused(static_cast<u16>(unused & 0xFFFFu));

            if (v.desc_size() >= 64)
                descriptor.set_itable_unused_hi(static_cast<u16>(unused >> 16));
        }

        // The bitmap block is written first, then the descriptor.  A failure to
        // write the descriptor rewinds the bitmap so the on-disk pair remains
        // consistent; a failure of the rewind itself is unrecoverable.
        bool commit_bitmap(volume& v, u32 group, group_descriptor& descriptor,
                           u64 bitmap_block, u8* bitmap, u32 index, bool value,
                           bool block_bitmap) {
            if (block_bitmap)
                refresh_block_bitmap_checksum(v, descriptor, bitmap);
            else
                refresh_inode_bitmap_checksum(v, descriptor, bitmap);

            if (!v.write_block(bitmap_block, bitmap)) {
                bit_assign(bitmap, index, !value);

                return false;
            }

            if (!v.write_group(group, descriptor)) {
                bit_assign(bitmap, index, !value);

                if (block_bitmap)
                    refresh_block_bitmap_checksum(v, descriptor, bitmap);
                else
                    refresh_inode_bitmap_checksum(v, descriptor, bitmap);

                (void) v.write_block(bitmap_block, bitmap);

                return false;
            }

            return true;
        }

        core::task<bool> commit_bitmap_async(volume& v, u32 group,
                                             group_descriptor& descriptor,
                                             u64 bitmap_block, u8* bitmap, u32 index,
                                             bool value, bool block_bitmap,
                                             core::cltoken token) {
            if (block_bitmap)
                refresh_block_bitmap_checksum(v, descriptor, bitmap);
            else
                refresh_inode_bitmap_checksum(v, descriptor, bitmap);

            if (!task_ok(co_await v.write_block_async(bitmap_block, bitmap, token))) {
                bit_assign(bitmap, index, !value);

                co_return false;
            }

            if (!task_ok(co_await v.write_group_async(group, descriptor, token))) {
                bit_assign(bitmap, index, !value);

                if (block_bitmap)
                    refresh_block_bitmap_checksum(v, descriptor, bitmap);
                else
                    refresh_inode_bitmap_checksum(v, descriptor, bitmap);

                (void) co_await v.write_block_async(bitmap_block, bitmap, token);

                co_return false;
            }

            co_return true;
        }

        bool locate_block(const volume& v, u64 block, u32& group, u32& index) {
            const u32 first = v.first_data_block();

            if (block < first || block >= v.blocks_count())
                return false;

            const u64 relative = block - first;
            const u64 found    = relative / v.blocks_per_group();

            if (found >= v.group_count())
                return false;

            group = static_cast<u32>(found);
            index = static_cast<u32>(relative % v.blocks_per_group());

            return true;
        }

        bool uses_meta_descriptor_layout(const volume& v, u32 group) {
            if (!v.has_meta_bg())
                return false;

            const u32 per_block = v.block_size() / v.desc_size();

            return per_block != 0 && group / per_block >= v.first_meta_bg();
        }

        bool hosts_meta_descriptor_block(const volume& v, u32 group) {
            if (!v.has_meta_bg())
                return false;

            const u32 per_block = v.block_size() / v.desc_size();

            if (per_block == 0 || group / per_block < v.first_meta_bg())
                return false;

            const u64 first = static_cast<u64>(group / per_block) * per_block;
            const u64 last  = first + per_block - 1;

            return group == first || group == first + 1 || group == last;
        }

        void mark_group_block(const volume& v, u8* bitmap, u64 base, u64 span,
                              u64 block) {
            if (block < base || block - base >= span)
                return;

            const u32 unit = v.allocation_unit();

            bit_assign(bitmap, static_cast<u32>((block - base) / unit), true);
        }

        /// A block that carries group metadata: the two bitmaps, the inode
        /// table, the superblock/GDT copies and their reserved growth area.
        /// Allocation bitmap padding (blocks past the group's last valid
        /// block) is metadata too because no file may own it.
        bool group_metadata_block(const volume& v, u32 group,
                                  const group_descriptor& descriptor, u64 block, u64 base,
                                  u64 span) {
            if (block < base || block - base >= span)
                return true;

            if (block == descriptor.block_bitmap() || block == descriptor.inode_bitmap())
                return true;

            const u64 table = descriptor.inode_table();
            const u64 table_bytes =
                static_cast<u64>(v.inodes_per_group()) * v.inode_size();

            if (v.block_size() != 0 && table_bytes != 0) {
                const u64 table_blocks =
                    (table_bytes + v.block_size() - 1) / v.block_size();

                if (block >= table && block - table < table_blocks)
                    return true;
            }

            if (uses_meta_descriptor_layout(v, group)) {
                if (v.has_backup_super(group) && block == base)
                    return true;

                if (hosts_meta_descriptor_block(v, group)) {
                    const u64 descriptor = base + (v.has_backup_super(group) ? 1u : 0u);

                    if (block == descriptor)
                        return true;
                }
            }
            else if (v.has_backup_super(group)) {
                const u64 gdt_bytes  = static_cast<u64>(v.group_count()) * v.desc_size();
                const u64 gdt_blocks = (gdt_bytes + v.block_size() - 1) / v.block_size() +
                                       v.sb().reserved_gdt_blocks();

                if (block >= base && block - base <= gdt_blocks)
                    return true;
            }

            return false;
        }

        u32 popcount(const u8* bitmap, u32 bits) {
            u32 count = 0;

            for (u32 index = 0; index < bits; ++index) {
                if (bit_test(bitmap, index))
                    ++count;
            }

            return count;
        }

        /// Convert a group-level free count (clusters on a bigalloc volume) to
        /// the superblock's block count.
        bool adjust_superblock_free_blocks(volume& v, u32 previous, u32 current) {
            const u64 unit  = v.allocation_unit();
            u64       total = v.sb().free_blocks_count();

            if (current >= previous) {
                total += static_cast<u64>(current - previous) * unit;
            }
            else {
                const u64 released = static_cast<u64>(previous - current) * unit;

                if (total < released)
                    return false;

                total -= released;
            }

            v.sb().set_free_blocks_count(total);
            v.mark_superblock_dirty();

            return true;
        }

        // A BG_BLOCK_UNINIT group has no meaningful block bitmap: rebuild it
        // from the group's own metadata, reserve the padding beyond the last
        // allocation unit and let first-fit run over the result.
        bool initialise_block_bitmap(volume& v, u32 group, group_descriptor& descriptor) {
            const u32 per_group        = v.blocks_per_group();
            const u32 block_size_value = v.block_size();
            const u32 unit             = v.allocation_unit();
            const u32 units_per_group  = per_group / unit;

            if (per_group == 0 || units_per_group == 0 || units_per_group % 8 != 0 ||
                units_per_group / 8 > 4096u)
                return false;

            const u64 base = static_cast<u64>(v.first_data_block()) +
                             static_cast<u64>(group) * per_group;
            const u64 blocks = v.blocks_count();

            if (base >= blocks)
                return false;

            const u64 remaining = blocks - base;
            const u64 span =
                remaining < per_group ? remaining : static_cast<u64>(per_group);

            if (span == 0 || span > per_group)
                return false;

            const u64 bitmap_block = descriptor.block_bitmap();

            if (bitmap_block == 0 || bitmap_block >= blocks)
                return false;

            u8 bitmap[4096]{};

            const u32 valid_units = static_cast<u32>((span + unit - 1) / unit);

            for (u32 index = valid_units; index < units_per_group; ++index) {
                bit_assign(bitmap, index, true);
            }

            mark_group_block(v, bitmap, base, span, bitmap_block);
            mark_group_block(v, bitmap, base, span, descriptor.inode_bitmap());

            const u64 inode_table = descriptor.inode_table();
            const u64 table_bytes =
                static_cast<u64>(v.inodes_per_group()) * v.inode_size();

            if (table_bytes == 0 || block_size_value == 0)
                return false;

            const u64 table_blocks =
                (table_bytes + block_size_value - 1) / block_size_value;

            for (u64 index = 0; index < table_blocks; ++index) {
                mark_group_block(v, bitmap, base, span, inode_table + index);
            }

            if (uses_meta_descriptor_layout(v, group)) {
                if (v.has_backup_super(group))
                    mark_group_block(v, bitmap, base, span, base);

                if (hosts_meta_descriptor_block(v, group)) {
                    const u64 descriptor_block =
                        base + (v.has_backup_super(group) ? 1u : 0u);

                    mark_group_block(v, bitmap, base, span, descriptor_block);
                }
            }
            else if (v.has_backup_super(group)) {
                const u64 gdt_bytes = static_cast<u64>(v.group_count()) * v.desc_size();
                const u64 gdt_blocks =
                    (gdt_bytes + block_size_value - 1) / block_size_value +
                    v.sb().reserved_gdt_blocks();

                // The backup superblock itself occupies base; the GDT copy and
                // its reserved growth area follow it.
                for (u64 index = 0; index <= gdt_blocks; ++index) {
                    mark_group_block(v, bitmap, base, span, base + index);
                }
            }

            const u32 previous = descriptor.free_blocks_count();
            if (previous > units_per_group)
                return false;

            const u32 free = valid_units - popcount(bitmap, valid_units);

            if (!v.write_block(bitmap_block, bitmap))
                return false;

            descriptor.set_free_blocks_count(free);
            descriptor.set_flags(
                static_cast<u16>(descriptor.flags() & ~group_flag_block_uninit));
            refresh_block_bitmap_checksum(v, descriptor, bitmap);

            if (!v.write_group(group, descriptor))
                return false;

            return adjust_superblock_free_blocks(v, previous, free);
        }

        // A BG_INODE_UNINIT group has neither a meaningful inode bitmap nor a
        // zeroed inode table.  Zero both, mark the group initialised and let
        // normal allocation run.  The tail group may hold fewer inodes than
        // `inodes_per_group`; its unused slots are bitmap padding.
        bool initialise_inode_group(volume& v, u32 group, group_descriptor& descriptor) {
            const u32 per_group        = v.inodes_per_group();
            const u32 inode_size_value = v.inode_size();
            const u32 block_size_value = v.block_size();

            if (per_group == 0 || inode_size_value == 0 || block_size_value == 0 ||
                per_group % 8 != 0 || per_group / 8 > 4096u)
                return false;

            const u64 bitmap_block = descriptor.inode_bitmap();
            const u64 blocks       = v.blocks_count();

            if (bitmap_block == 0 || bitmap_block >= blocks)
                return false;

            const u32 valid = group_inode_count(group, per_group, v.inodes_count());

            u8 bitmap[4096]{};

            if (valid == 0) {
                for (u32 byte = 0; byte < block_size_value; ++byte) {
                    bitmap[byte] = 0xFF;
                }

                if (!v.write_block(bitmap_block, bitmap))
                    return false;

                descriptor.set_free_inodes_count(0);
                descriptor.set_used_dirs_count(0);
                descriptor.set_itable_unused(0);
                descriptor.set_itable_unused_hi(0);
                descriptor.set_flags(
                    static_cast<u16>((descriptor.flags() & ~group_flag_inode_uninit) |
                                     group_flag_inode_zeroed));
                refresh_inode_bitmap_checksum(v, descriptor, bitmap);

                return v.write_group(group, descriptor);
            }

            const u64 table = descriptor.inode_table();

            if (table == 0 || table >= blocks)
                return false;

            const u64 table_bytes = static_cast<u64>(per_group) * inode_size_value;
            const u64 table_blocks =
                (table_bytes + block_size_value - 1) / block_size_value;

            if (table_blocks > blocks - table)
                return false;

            u8 zero[4096]{};

            for (u64 index = 0; index < table_blocks; ++index) {
                if (!v.write_block(table + index, zero))
                    return false;
            }

            for (u32 bit = valid; bit < block_size_value * 8; ++bit) {
                bit_assign(bitmap, bit, true);
            }

            if (!v.write_block(bitmap_block, bitmap))
                return false;

            descriptor.set_free_inodes_count(valid);
            descriptor.set_used_dirs_count(0);
            descriptor.set_itable_unused(static_cast<u16>(valid & 0xFFFFu));

            if (v.desc_size() >= 64)
                descriptor.set_itable_unused_hi(static_cast<u16>(valid >> 16));

            descriptor.set_flags(
                static_cast<u16>((descriptor.flags() & ~group_flag_inode_uninit) |
                                 group_flag_inode_zeroed));

            refresh_inode_bitmap_checksum(v, descriptor, bitmap);

            return v.write_group(group, descriptor);
        }

        u16 extra_isize_for(const volume& v) {
            const u32 room  = v.inode_size() - 128;
            u32       value = v.sb().want_extra_isize();

            if (value > room)
                value = room;

            value &= ~u32{3};

            if (value == 0 && room >= 32)
                value = 32;

            return static_cast<u16>(value);
        }

        bool initialise_inode(volume& v, node_type_sync type, u32 number,
                              inode_record& out) {
            out            = inode_record{};
            out.number     = number;
            out.inode_size = v.inode_size();

            out.set_mode(mode_for(type));
            out.set_links_count(1);
            out.set_generation(0);
            out.set_extra_isize(extra_isize_for(v));

            const fs::file_timestamps stamps = fs::current_timestamps();

            (void) out.set_atime_time(stamps.atime_sec, stamps.atime_nsec);
            (void) out.set_ctime_time(stamps.ctime_sec, stamps.ctime_nsec);
            (void) out.set_mtime_time(stamps.mtime_sec, stamps.mtime_nsec);
            (void) out.set_crtime_time(stamps.ctime_sec, stamps.ctime_nsec);

            if ((type == node_type_sync::regular || type == node_type_sync::directory) &&
                v.has_extents_feature()) {
                out.set_flags(inode_extents);
                out.init_extent_root();
            }

            return v.write_inode(out);
        }
    } // namespace

    space::space(volume& v) : _v(v) {}

    u32 space::alloc_group(bool inode_group) {
        const u32 groups = _v.group_count();

        u32& hint = inode_group ? _inode_group : _block_group;

        if (groups == 0)
            return 0;

        if (hint >= groups)
            hint = 0;

        return hint;
    }

    void space::note_group(bool inode_group, u32 group) {
        (inode_group ? _inode_group : _block_group) = group;
    }

    bool space::alloc_block(u64& block) {
        const u32 groups = _v.group_count();
        const u32 first  = alloc_group(false);

        for (u32 i = 0; i < groups; ++i) {
            const u32 group = (first + i) % groups;

            if (alloc_block_in_group(group, block)) {
                note_group(false, group);

                return true;
            }
        }

        return false;
    }

    bool space::alloc_block_run(u64& block, u32 count) {
        if (!_v.writable() || count == 0 || _v.allocation_unit() != 1)
            return false;

        const u32 groups = _v.group_count();
        const u32 first  = alloc_group(false);

        for (u32 i = 0; i < groups; ++i) {
            const u32 group = (first + i) % groups;

            if (group >= _v.group_count())
                return false;

            group_descriptor descriptor;

            if (!_v.read_group(group, descriptor))
                return false;

            if ((descriptor.flags() & group_flag_block_uninit) != 0) {
                if (!initialise_block_bitmap(_v, group, descriptor))
                    return false;
            }

            const u64 bitmap_block = descriptor.block_bitmap();

            if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
                return false;

            u8 bitmap[4096];

            if (!_v.read_block(bitmap_block, bitmap))
                return false;

            if (!verify_block_bitmap_checksum(_v, descriptor, bitmap))
                return false;

            const u32 per_group = _v.blocks_per_group();
            const u64 base      = static_cast<u64>(_v.first_data_block()) +
                             static_cast<u64>(group) * per_group;

            if (base >= _v.blocks_count())
                continue;

            const u64 remaining_blocks = _v.blocks_count() - base;
            const u32 member_count     = remaining_blocks < per_group
                                             ? static_cast<u32>(remaining_blocks)
                                             : per_group;

            u32 run_start = 0;
            u32 run_len   = 0;

            for (u32 index = 0; index < member_count; ++index) {
                const u64 candidate = base + static_cast<u64>(index);

                if (candidate == 0 || bit_test(bitmap, index)) {
                    run_len = 0;

                    continue;
                }

                if (run_len == 0)
                    run_start = index;

                ++run_len;

                if (run_len != count)
                    continue;

                for (u32 j = 0; j < count; ++j) {
                    bit_assign(bitmap, run_start + j, true);
                }

                const u32 old_free = descriptor.free_blocks_count();

                descriptor.set_free_blocks_count(old_free < count ? 0 : old_free - count);

                refresh_block_bitmap_checksum(_v, descriptor, bitmap);

                if (!_v.write_block(bitmap_block, bitmap)) {
                    for (u32 j = 0; j < count; ++j) {
                        bit_assign(bitmap, run_start + j, false);
                    }

                    return false;
                }

                if (!_v.write_group(group, descriptor)) {
                    for (u32 j = 0; j < count; ++j) {
                        bit_assign(bitmap, run_start + j, false);
                    }

                    descriptor.set_free_blocks_count(old_free);
                    refresh_block_bitmap_checksum(_v, descriptor, bitmap);
                    (void) _v.write_block(bitmap_block, bitmap);

                    return false;
                }

                const u64 super_free = _v.sb().free_blocks_count();

                _v.sb().set_free_blocks_count(super_free < count ? 0
                                                                 : super_free - count);
                _v.mark_superblock_dirty();
                note_group(false, group);

                block = base + static_cast<u64>(run_start);

                return true;
            }
        }

        return false;
    }

    bool space::alloc_block_in_group(u32 group, u64& block) {
        if (!_v.writable() || group >= _v.group_count())
            return false;

        group_descriptor descriptor;

        if (!_v.read_group(group, descriptor))
            return false;

        if ((descriptor.flags() & group_flag_block_uninit) != 0) {
            if (!initialise_block_bitmap(_v, group, descriptor))
                return false;
        }

        const u64 bitmap_block = descriptor.block_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            return false;

        u8 bitmap[4096];

        if (!_v.read_block(bitmap_block, bitmap))
            return false;

        if (!verify_block_bitmap_checksum(_v, descriptor, bitmap))
            return false;

        const u32 per_group       = _v.blocks_per_group();
        const u32 unit            = _v.allocation_unit();
        const u32 units_per_group = per_group / unit;
        const u64 base =
            static_cast<u64>(_v.first_data_block()) + static_cast<u64>(group) * per_group;

        for (u32 index = 0; index < units_per_group; ++index) {
            const u64 candidate = base + static_cast<u64>(index) * unit;

            if (candidate >= _v.blocks_count())
                break;

            if (candidate == 0 || bit_test(bitmap, index))
                continue;

            if (candidate + unit > _v.blocks_count())
                break;

            bit_assign(bitmap, index, true);

            const u32 free = descriptor.free_blocks_count();

            descriptor.set_free_blocks_count(free == 0 ? 0 : free - 1);

            if (!commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, index, true,
                               true))
                return false;

            const u64 super_free = _v.sb().free_blocks_count();

            _v.sb().set_free_blocks_count(super_free < unit ? 0 : super_free - unit);
            _v.mark_superblock_dirty();

            block = candidate;

            return true;
        }

        return false;
    }

    bool space::free_block(u64 block) {
        bool released = false;

        return release_block(block, released) && released;
    }

    bool space::release_block(u64 block, bool& released) {
        released = false;

        u32 group = 0;
        u32 index = 0;

        if (!_v.writable() || !locate_block(_v, block, group, index))
            return false;

        const u32 unit = _v.allocation_unit();

        if (index % unit != 0)
            return false;

        group_descriptor descriptor;

        if (!_v.read_group(group, descriptor))
            return false;

        const u64 base = static_cast<u64>(_v.first_data_block()) +
                         static_cast<u64>(group) * _v.blocks_per_group();
        const u64 remaining = _v.blocks_count() - base;
        const u64 span      = remaining < _v.blocks_per_group()
                                  ? remaining
                                  : static_cast<u64>(_v.blocks_per_group());

        for (u32 offset = 0; offset < unit; ++offset) {
            if (group_metadata_block(_v, group, descriptor, block + offset, base, span))
                return false;
        }

        if ((descriptor.flags() & group_flag_block_uninit) != 0)
            return false;

        const u64 bitmap_block = descriptor.block_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            return false;

        u8 bitmap[4096];

        if (!_v.read_block(bitmap_block, bitmap))
            return false;

        if (!verify_block_bitmap_checksum(_v, descriptor, bitmap))
            return false;

        const u32 bit = index / unit;

        if (!bit_test(bitmap, bit))
            return true;

        bit_assign(bitmap, bit, false);
        descriptor.set_free_blocks_count(descriptor.free_blocks_count() + 1);

        if (!commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, bit, false, true))
            return false;

        _v.sb().set_free_blocks_count(_v.sb().free_blocks_count() + unit);
        _v.mark_superblock_dirty();

        released = true;

        return true;
    }

    bool space::alloc_inode(node_type_sync type, inode_record& out) {
        const u16 mode = mode_for(type);

        if (!_v.writable() || mode == 0)
            return false;

        const u32 per_group = _v.inodes_per_group();
        const u32 first_ino = _v.sb().first_ino();
        const u32 total     = _v.inodes_count();

        const u32 groups = _v.group_count();
        const u32 first  = alloc_group(true);

        for (u32 i = 0; i < groups; ++i) {
            const u32 group = (first + i) % groups;

            group_descriptor descriptor;

            if (!_v.read_group(group, descriptor))
                return false;

            if ((descriptor.flags() & group_flag_inode_uninit) != 0 &&
                !initialise_inode_group(_v, group, descriptor))
                continue;

            const u64 bitmap_block = descriptor.inode_bitmap();

            if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
                return false;

            u8 bitmap[4096];

            if (!_v.read_block(bitmap_block, bitmap))
                return false;

            if (!verify_inode_bitmap_checksum(_v, descriptor, bitmap))
                return false;

            for (u32 index = 0; index < per_group; ++index) {
                const u64 number = static_cast<u64>(group) * per_group + index + 1;
                if (number > total)
                    break;

                if (number < first_ino || bit_test(bitmap, index))
                    continue;

                bit_assign(bitmap, index, true);

                const u32 free_inodes = descriptor.free_inodes_count();

                descriptor.set_free_inodes_count(free_inodes == 0 ? 0 : free_inodes - 1);

                if (type == node_type_sync::directory)
                    descriptor.set_used_dirs_count(descriptor.used_dirs_count() + 1);

                refresh_itable_unused(_v, descriptor, bitmap);

                if (!commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, index,
                                   true, false))
                    return false;

                const u32 super_free = _v.sb().free_inodes_count();
                if (super_free != 0)
                    _v.sb().set_free_inodes_count(super_free - 1);

                _v.mark_superblock_dirty();

                if (initialise_inode(_v, type, static_cast<u32>(number), out)) {
                    note_group(true, group);

                    return true;
                }

                bit_assign(bitmap, index, false);
                descriptor.set_free_inodes_count(descriptor.free_inodes_count() + 1);

                if (type == node_type_sync::directory &&
                    descriptor.used_dirs_count() != 0)
                    descriptor.set_used_dirs_count(descriptor.used_dirs_count() - 1);

                refresh_itable_unused(_v, descriptor, bitmap);

                if (commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, index,
                                  false, false)) {
                    if (_v.sb().free_inodes_count() < _v.inodes_count())
                        _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() + 1);

                    _v.mark_superblock_dirty();
                }

                return false;
            }
        }

        return false;
    }

    bool space::free_inode(inode_record& node) {
        if (!_v.writable())
            return false;

        const u32 number    = node.number;
        const u32 per_group = _v.inodes_per_group();

        if (number < _v.sb().first_ino() || number > _v.inodes_count())
            return false;

        const u32 group = (number - 1) / per_group;
        const u32 index = (number - 1) % per_group;

        if (group >= _v.group_count())
            return false;

        group_descriptor descriptor;

        if (!_v.read_group(group, descriptor))
            return false;

        if ((descriptor.flags() & group_flag_inode_uninit) != 0)
            return false;

        const u64 bitmap_block = descriptor.inode_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            return false;

        u8 bitmap[4096];

        if (!_v.read_block(bitmap_block, bitmap))
            return false;

        if (!verify_inode_bitmap_checksum(_v, descriptor, bitmap))
            return false;

        if (!bit_test(bitmap, index))
            return false;

        const bool directory = node.is_directory();
        const u32  now       = static_cast<u32>(fs::current_timestamps().ctime_sec);

        node.set_links_count(0);
        node.set_dtime(now);

        bit_assign(bitmap, index, false);
        descriptor.set_free_inodes_count(descriptor.free_inodes_count() + 1);

        if (directory && descriptor.used_dirs_count() != 0)
            descriptor.set_used_dirs_count(descriptor.used_dirs_count() - 1);

        refresh_itable_unused(_v, descriptor, bitmap);

        if (!commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, index, false,
                           false))
            return false;

        if (_v.sb().free_inodes_count() < _v.inodes_count())
            _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() + 1);

        _v.mark_superblock_dirty();

        if (_v.write_inode(node))
            return true;

        bit_assign(bitmap, index, true);
        descriptor.set_free_inodes_count(descriptor.free_inodes_count() - 1);

        if (directory)
            descriptor.set_used_dirs_count(descriptor.used_dirs_count() + 1);

        refresh_itable_unused(_v, descriptor, bitmap);

        if (commit_bitmap(_v, group, descriptor, bitmap_block, bitmap, index, true,
                          false)) {
            if (_v.sb().free_inodes_count() != 0)
                _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() - 1);

            _v.mark_superblock_dirty();
        }

        return false;
    }

    core::task<bool> space::alloc_block_async(u64& block, core::cltoken token) {
        const u32 groups = _v.group_count();
        const u32 first  = alloc_group(false);

        for (u32 i = 0; i < groups; ++i) {
            const u32 group = (first + i) % groups;

            if (task_ok(co_await alloc_block_in_group_async(group, block, token))) {
                note_group(false, group);

                co_return true;
            }
        }

        co_return false;
    }

    core::task<bool> space::alloc_block_in_group_async(u32 group, u64& block,
                                                       core::cltoken token) {
        if (!_v.writable() || group >= _v.group_count())
            co_return false;

        group_descriptor descriptor;

        if (!task_ok(co_await _v.read_group_async(group, descriptor, token)))
            co_return false;

        if ((descriptor.flags() & group_flag_block_uninit) != 0) {
            // The uninit group is initialised once per group with the
            // synchronous helper; it is a one-time metadata write and keeps
            // the async path free of a duplicated bitmap builder.
            if (!initialise_block_bitmap(_v, group, descriptor))
                co_return false;
        }

        const u64 bitmap_block = descriptor.block_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            co_return false;

        u8 bitmap[4096];

        if (!task_ok(co_await _v.read_block_async(bitmap_block, bitmap, token)))
            co_return false;

        if (!verify_block_bitmap_checksum(_v, descriptor, bitmap))
            co_return false;

        const u32 per_group       = _v.blocks_per_group();
        const u32 unit            = _v.allocation_unit();
        const u32 units_per_group = per_group / unit;
        const u64 base =
            static_cast<u64>(_v.first_data_block()) + static_cast<u64>(group) * per_group;

        for (u32 index = 0; index < units_per_group; ++index) {
            const u64 candidate = base + static_cast<u64>(index) * unit;

            if (candidate >= _v.blocks_count())
                break;

            if (candidate == 0 || bit_test(bitmap, index))
                continue;

            if (candidate + unit > _v.blocks_count())
                break;

            bit_assign(bitmap, index, true);

            const u32 free = descriptor.free_blocks_count();

            descriptor.set_free_blocks_count(free == 0 ? 0 : free - 1);

            if (!task_ok(co_await commit_bitmap_async(_v, group, descriptor, bitmap_block,
                                                      bitmap, index, true, true, token)))
                co_return false;

            const u64 super_free = _v.sb().free_blocks_count();

            _v.sb().set_free_blocks_count(super_free < unit ? 0 : super_free - unit);
            _v.mark_superblock_dirty();

            block = candidate;

            co_return true;
        }

        co_return false;
    }

    core::task<bool> space::free_block_async(u64 block, core::cltoken token) {
        bool released = false;

        co_return co_await release_block_async(block, released, token) && released;
    }

    core::task<bool> space::release_block_async(u64 block, bool& released,
                                                core::cltoken token) {
        released = false;

        u32 group = 0;
        u32 index = 0;

        if (!_v.writable() || !locate_block(_v, block, group, index))
            co_return false;

        const u32 unit = _v.allocation_unit();

        if (index % unit != 0)
            co_return false;

        group_descriptor descriptor;

        if (!task_ok(co_await _v.read_group_async(group, descriptor, token)))
            co_return false;

        const u64 base = static_cast<u64>(_v.first_data_block()) +
                         static_cast<u64>(group) * _v.blocks_per_group();
        const u64 remaining = _v.blocks_count() - base;
        const u64 span      = remaining < _v.blocks_per_group()
                                  ? remaining
                                  : static_cast<u64>(_v.blocks_per_group());

        for (u32 offset = 0; offset < unit; ++offset) {
            if (group_metadata_block(_v, group, descriptor, block + offset, base, span))
                co_return false;
        }

        if ((descriptor.flags() & group_flag_block_uninit) != 0)
            co_return false;

        const u64 bitmap_block = descriptor.block_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            co_return false;

        u8 bitmap[4096];

        if (!task_ok(co_await _v.read_block_async(bitmap_block, bitmap, token)))
            co_return false;

        if (!verify_block_bitmap_checksum(_v, descriptor, bitmap))
            co_return false;

        const u32 bit = index / unit;

        if (!bit_test(bitmap, bit))
            co_return true;

        bit_assign(bitmap, bit, false);
        descriptor.set_free_blocks_count(descriptor.free_blocks_count() + 1);

        if (!task_ok(co_await commit_bitmap_async(_v, group, descriptor, bitmap_block,
                                                  bitmap, bit, false, true, token)))
            co_return false;

        _v.sb().set_free_blocks_count(_v.sb().free_blocks_count() + unit);
        _v.mark_superblock_dirty();

        released = true;

        co_return true;
    }

    core::task<bool> space::alloc_inode_async(node_type_sync type, inode_record& out,
                                              core::cltoken token) {
        const u16 mode = mode_for(type);

        if (!_v.writable() || mode == 0)
            co_return false;

        const u32 per_group = _v.inodes_per_group();
        const u32 first_ino = _v.sb().first_ino();
        const u32 total     = _v.inodes_count();

        const u32 groups = _v.group_count();
        const u32 first  = alloc_group(true);

        for (u32 i = 0; i < groups; ++i) {
            const u32 group = (first + i) % groups;

            group_descriptor descriptor;

            if (!task_ok(co_await _v.read_group_async(group, descriptor, token)))
                co_return false;

            if ((descriptor.flags() & group_flag_inode_uninit) != 0) {
                if (!initialise_inode_group(_v, group, descriptor))
                    continue;
            }

            const u64 bitmap_block = descriptor.inode_bitmap();

            if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
                co_return false;

            u8 bitmap[4096];

            if (!task_ok(co_await _v.read_block_async(bitmap_block, bitmap, token)))
                co_return false;

            if (!verify_inode_bitmap_checksum(_v, descriptor, bitmap))
                co_return false;

            for (u32 index = 0; index < per_group; ++index) {
                const u64 number = static_cast<u64>(group) * per_group + index + 1;
                if (number > total)
                    break;

                if (number < first_ino || bit_test(bitmap, index))
                    continue;

                bit_assign(bitmap, index, true);

                const u32 free_inodes = descriptor.free_inodes_count();

                descriptor.set_free_inodes_count(free_inodes == 0 ? 0 : free_inodes - 1);

                if (type == node_type_sync::directory)
                    descriptor.set_used_dirs_count(descriptor.used_dirs_count() + 1);

                refresh_itable_unused(_v, descriptor, bitmap);

                if (!task_ok(co_await commit_bitmap_async(_v, group, descriptor,
                                                          bitmap_block, bitmap, index,
                                                          true, false, token)))
                    co_return false;

                const u32 super_free = _v.sb().free_inodes_count();
                if (super_free != 0)
                    _v.sb().set_free_inodes_count(super_free - 1);

                _v.mark_superblock_dirty();

                if (initialise_inode(_v, type, static_cast<u32>(number), out)) {
                    note_group(true, group);

                    co_return true;
                }

                bit_assign(bitmap, index, false);
                descriptor.set_free_inodes_count(descriptor.free_inodes_count() + 1);

                if (type == node_type_sync::directory &&
                    descriptor.used_dirs_count() != 0)
                    descriptor.set_used_dirs_count(descriptor.used_dirs_count() - 1);

                refresh_itable_unused(_v, descriptor, bitmap);

                if (task_ok(co_await commit_bitmap_async(_v, group, descriptor,
                                                         bitmap_block, bitmap, index,
                                                         false, false, token))) {
                    if (_v.sb().free_inodes_count() < _v.inodes_count())
                        _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() + 1);

                    _v.mark_superblock_dirty();
                }

                co_return false;
            }
        }

        co_return false;
    }

    core::task<bool> space::free_inode_async(inode_record& node, core::cltoken token) {
        if (!_v.writable())
            co_return false;

        const u32 number    = node.number;
        const u32 per_group = _v.inodes_per_group();

        if (number < _v.sb().first_ino() || number > _v.inodes_count())
            co_return false;

        const u32 group = (number - 1) / per_group;
        const u32 index = (number - 1) % per_group;

        if (group >= _v.group_count())
            co_return false;

        group_descriptor descriptor;

        if (!task_ok(co_await _v.read_group_async(group, descriptor, token)))
            co_return false;

        if ((descriptor.flags() & group_flag_inode_uninit) != 0)
            co_return false;

        const u64 bitmap_block = descriptor.inode_bitmap();

        if (bitmap_block == 0 || bitmap_block >= _v.blocks_count())
            co_return false;

        u8 bitmap[4096];

        if (!task_ok(co_await _v.read_block_async(bitmap_block, bitmap, token)))
            co_return false;

        if (!verify_inode_bitmap_checksum(_v, descriptor, bitmap))
            co_return false;

        if (!bit_test(bitmap, index))
            co_return false;

        const bool directory = node.is_directory();
        const u32  now       = static_cast<u32>(fs::current_timestamps().ctime_sec);

        node.set_links_count(0);
        node.set_dtime(now);

        bit_assign(bitmap, index, false);
        descriptor.set_free_inodes_count(descriptor.free_inodes_count() + 1);

        if (directory && descriptor.used_dirs_count() != 0)
            descriptor.set_used_dirs_count(descriptor.used_dirs_count() - 1);

        refresh_itable_unused(_v, descriptor, bitmap);

        if (!task_ok(co_await commit_bitmap_async(_v, group, descriptor, bitmap_block,
                                                  bitmap, index, false, false, token)))
            co_return false;

        if (_v.sb().free_inodes_count() < _v.inodes_count())
            _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() + 1);

        _v.mark_superblock_dirty();

        if (task_ok(co_await _v.write_inode_async(node, token)))
            co_return true;

        bit_assign(bitmap, index, true);
        descriptor.set_free_inodes_count(descriptor.free_inodes_count() - 1);

        if (directory)
            descriptor.set_used_dirs_count(descriptor.used_dirs_count() + 1);

        refresh_itable_unused(_v, descriptor, bitmap);

        if (task_ok(co_await commit_bitmap_async(_v, group, descriptor, bitmap_block,
                                                 bitmap, index, true, false, token))) {
            if (_v.sb().free_inodes_count() != 0)
                _v.sb().set_free_inodes_count(_v.sb().free_inodes_count() - 1);

            _v.mark_superblock_dirty();
        }

        co_return false;
    }

    bool space::flush() {
        return _v.sync();
    }
} // namespace astia::ext4
