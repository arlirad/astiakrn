#include "quota.hpp"

#include <astia/log.hpp>

#include "extent.hpp"
#include "indirect.hpp"

namespace astia::ext4 {
    using logs = astia::log::context<"ext4">;

    namespace {
        constexpr u32 user_magic    = 0xD9C01F11;
        constexpr u32 group_magic   = 0xD9C01927;
        constexpr u32 project_magic = 0xD9C03F14;

        constexpr u32 info_offset   = 8;
        constexpr u32 qtree_depth   = 4;
        constexpr u32 qblock_size   = 1024;
        constexpr u32 leaf_header   = 16;
        constexpr u32 entry_r0_size = 48;
        constexpr u32 entry_r1_size = 72;

        u32 magic_for(quota_type type) {
            switch (type) {
            case quota_type::user:
                return user_magic;
            case quota_type::group:
                return group_magic;
            case quota_type::project:
                return project_magic;
            default:
                return 0;
            }
        }

        bool type_for_magic(u32 magic, quota_type& type) {
            switch (magic) {
            case user_magic:
                type = quota_type::user;

                return true;
            case group_magic:
                type = quota_type::group;

                return true;
            case project_magic:
                type = quota_type::project;

                return true;
            default:
                return false;
            }
        }

        u32 id_byte(u32 id, u32 depth) {
            return (id >> ((qtree_depth - depth - 1) * 8)) & 0xFF;
        }

        bool entry_unused(const u8* entry, u32 size) {
            for (u32 i = 0; i < size; ++i) {
                if (entry[i] != 0)
                    return false;
            }

            return true;
        }

        u32 entry_count(u32 version) {
            return version == 0 ? entry_r0_size : entry_r1_size;
        }

        u32 entry_capacity(u32 version) {
            return (qblock_size - leaf_header) / entry_count(version);
        }
    } // namespace

    u32 quota_inode_number(const volume& v, quota_type type) {
        switch (type) {
        case quota_type::group:
            return v.sb().group_quota_inum();
        case quota_type::project:
            return v.sb().project_quota_inum();
        default:
            return v.sb().user_quota_inum();
        }
    }

    quota_file::quota_file(volume& v, space& alloc, inode_record& inode)
        : _volume(v), _space(alloc), _inode(inode) {}

    bool quota_file::open() {
        _opened = false;

        if (!_inode.is_regular()) {
            logs::error("quota inode %u is not a regular file",
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        u8 header[quota_block_size]{};

        if (!read_inode_bytes(0, header, quota_block_size)) {
            logs::error("cannot read quota inode %u header",
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        const u32 magic = load32(header);

        if (!type_for_magic(magic, _type)) {
            logs::error("quota inode %u has bad magic 0x%x",
                        static_cast<unsigned>(_inode.number), magic);

            return false;
        }

        _version = load32(header + 4);

        if (_version != 0 && _version != 1) {
            logs::error("quota inode %u has unsupported version %u",
                        static_cast<unsigned>(_inode.number),
                        static_cast<unsigned>(_version));

            return false;
        }

        _entry_size = entry_count(_version);
        _capacity   = entry_capacity(_version);
        _bgrace     = load32(header + info_offset);
        _igrace     = load32(header + info_offset + 4);
        _flags      = load32(header + info_offset + 8);
        _blocks     = load32(header + info_offset + 12);
        _free_blk   = load32(header + info_offset + 16);
        _free_entry = load32(header + info_offset + 20);

        const u64 required = static_cast<u64>(_blocks) * quota_block_size;

        if (_inode.size() < required) {
            logs::error("quota inode %u size %llu is below %llu",
                        static_cast<unsigned>(_inode.number),
                        static_cast<unsigned long long>(_inode.size()),
                        static_cast<unsigned long long>(required));

            return false;
        }

        if (_free_blk >= _blocks || _free_entry >= _blocks) {
            logs::error(
                "quota inode %u has corrupt free lists %u/%u of %u",
                static_cast<unsigned>(_inode.number), static_cast<unsigned>(_free_blk),
                static_cast<unsigned>(_free_entry), static_cast<unsigned>(_blocks));

            return false;
        }

        _opened = true;

        return true;
    }

    bool quota_file::scan(visit_fn visit, void* context) {
        if (!_opened) {
            logs::error("quota file scan before open");

            return false;
        }

        if (_blocks > max_quota_blocks) {
            logs::error("quota file has %u blocks, above the %u-block limit",
                        static_cast<unsigned>(_blocks),
                        static_cast<unsigned>(max_quota_blocks));

            return false;
        }

        for (u32 i = 0; i < sizeof _visited; ++i) {
            _visited[i] = 0;
        }

        if (_blocks <= tree_offset)
            return true;

        return scan_node(tree_offset, 0, visit, context);
    }

    bool quota_file::scan_node(u32 block, u32 depth, visit_fn visit, void* context) {
        if (block >= _blocks) {
            logs::error("quota tree reference %u is outside %u blocks",
                        static_cast<unsigned>(block), static_cast<unsigned>(_blocks));

            return false;
        }

        if (!mark_visited(block)) {
            logs::error("quota tree block %u is referenced more than once",
                        static_cast<unsigned>(block));

            return false;
        }

        u8 buffer[quota_block_size]{};

        if (!read_quota_block(block, buffer)) {
            logs::error("cannot read quota tree block %u", static_cast<unsigned>(block));

            return false;
        }

        for (u32 index = 0; index < node_references; ++index) {
            const u32 child = load32(buffer + index * 4);
            if (child == 0)
                continue;

            if (child >= _blocks) {
                logs::error("quota tree reference %u is outside %u blocks",
                            static_cast<unsigned>(child), static_cast<unsigned>(_blocks));

                return false;
            }

            if (depth + 1 == tree_depth) {
                // A leaf may legitimately serve several index slots; report
                // its entries once and ignore the repeated reference.
                if (!mark_visited(child))
                    continue;

                if (!scan_leaf(child, visit, context))
                    return false;
            }
            else if (!scan_node(child, depth + 1, visit, context)) {
                return false;
            }
        }

        return true;
    }

    bool quota_file::scan_leaf(u32 block, visit_fn visit, void* context) {
        u8 buffer[quota_block_size]{};

        if (!read_quota_block(block, buffer)) {
            logs::error("cannot read quota leaf block %u", static_cast<unsigned>(block));

            return false;
        }

        for (u32 index = 0; index < _capacity; ++index) {
            const u8* source = buffer + leaf_header_size + index * _entry_size;

            if (entry_unused(source, _entry_size))
                continue;

            quota_dquot value;

            decode_entry(source, value);

            if (!visit(context, value))
                return false;
        }

        return true;
    }

    bool quota_file::mark_visited(u32 block) {
        if (block >= max_quota_blocks)
            return false;

        const u8 mask = static_cast<u8>(1u << (block % 8));

        if ((_visited[block / 8] & mask) != 0)
            return false;

        _visited[block / 8] = static_cast<u8>(_visited[block / 8] | mask);

        return true;
    }

    u32 quota_file::tree_blocks(const quota_dquot* entries, u32 count, u32 depth) const {
        if (depth + 1 == tree_depth)
            return 1 + (count + _capacity - 1) / _capacity;

        u32 blocks   = 1;
        u32 position = 0;

        while (position < count) {
            const u32 index = id_byte(entries[position].id, depth);
            u32       end   = position + 1;

            while (end < count && id_byte(entries[end].id, depth) == index) {
                ++end;
            }

            blocks += tree_blocks(entries + position, end - position, depth + 1);
            position = end;
        }

        return blocks;
    }

    u32 quota_file::required_blocks(const quota_dquot* entries, u32 count) const {
        if (count != 0 && entries == nullptr)
            return 0;

        return 1 + tree_blocks(entries, count, 0);
    }

    bool quota_file::grow(u32 blocks) {
        if (!_volume.writable() || blocks == 0 || blocks > max_quota_blocks)
            return false;

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > sector_size_max)
            return false;

        const u64 needed    = static_cast<u64>(blocks) * quota_block_size;
        const u64 fs_blocks = (needed + block_size - 1) / block_size;

        if (fs_blocks > max_quota_blocks)
            return false;

        for (u64 logical = 0; logical < fs_blocks; ++logical) {
            u64 physical = 0;

            if (!map_block(static_cast<u32>(logical), true, physical) || physical == 0)
                return false;
        }

        _inode.set_size(needed);

        return _volume.write_inode(_inode);
    }

    bool quota_file::rebuild(const quota_dquot* entries, u32 count) {
        if (!_opened) {
            logs::error("quota rebuild before open");

            return false;
        }

        if (!_volume.writable()) {
            logs::error("quota rebuild on a read-only volume");

            return false;
        }

        if (entries == nullptr && count != 0) {
            logs::error("quota rebuild without entries");

            return false;
        }

        for (u32 i = 1; i < count; ++i) {
            if (entries[i].id <= entries[i - 1].id) {
                logs::error("quota rebuild entries are not strictly ordered at %u",
                            static_cast<unsigned>(entries[i].id));

                return false;
            }
        }

        _next_block = tree_offset;

        u32 root_block = 0;
        u64 root_phys  = 0;

        if (!allocate_quota_block(root_block, root_phys))
            return false;

        if (!build_node(entries, count, 0, root_block))
            return false;

        const u32 blocks = _next_block;

        u8 header[quota_block_size]{};

        store32(header, magic_for(_type));
        store32(header + 4, _version);
        store32(header + info_offset, _bgrace);
        store32(header + info_offset + 4, _igrace);
        store32(header + info_offset + 8, _flags);
        store32(header + info_offset + 12, blocks);
        store32(header + info_offset + 16, 0);
        store32(header + info_offset + 20, 0);

        if (!write_inode_bytes(0, header, quota_block_size)) {
            logs::error("cannot write quota inode %u header",
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        _blocks     = blocks;
        _free_blk   = 0;
        _free_entry = 0;

        const u64 needed = static_cast<u64>(blocks) * quota_block_size;

        if (_inode.size() < needed)
            _inode.set_size(needed);

        if (!_volume.write_inode(_inode)) {
            logs::error("cannot write quota inode %u",
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        return true;
    }

    bool quota_file::build_node(const quota_dquot* entries, u32 count, u32 depth,
                                u32 block) {
        u8 references[quota_block_size]{};

        if (depth + 1 == tree_depth)
            return build_leaf(entries, count, references) &&
                   write_quota_block(block, references);

        u32 position = 0;

        while (position < count) {
            const u32 index = id_byte(entries[position].id, depth);
            u32       end   = position + 1;

            while (end < count && id_byte(entries[end].id, depth) == index) {
                ++end;
            }

            u32 child      = 0;
            u64 child_phys = 0;

            if (!allocate_quota_block(child, child_phys) ||
                !build_node(entries + position, end - position, depth + 1, child))
                return false;

            store32(references + index * 4, child);

            position = end;
        }

        return write_quota_block(block, references);
    }

    bool quota_file::build_leaf(const quota_dquot* entries, u32 count, u8* references) {
        u32 position = 0;

        while (position < count) {
            u32 low_bytes[max_leaf_pending]{};
            u32 amount = 0;

            while (position < count && amount < _capacity) {
                low_bytes[amount++] = id_byte(entries[position].id, tree_depth - 1);

                ++position;
            }

            if (!emit_leaf(entries + position - amount, low_bytes, amount, references))
                return false;
        }

        return true;
    }

    bool quota_file::emit_leaf(const quota_dquot* entries, const u32* low_bytes,
                               u32 count, u8* references) {
        if (count == 0)
            return true;

        u32 block = 0;
        u64 phys  = 0;

        if (!allocate_quota_block(block, phys))
            return false;

        u8 buffer[quota_block_size]{};

        store32(buffer, 0);
        store32(buffer + 4, 0);
        store16(buffer + 8, static_cast<u16>(count));
        store16(buffer + 10, 0);
        store32(buffer + 12, 0);

        for (u32 i = 0; i < count; ++i) {
            encode_entry(buffer + leaf_header_size + i * _entry_size, entries[i]);
        }

        if (!write_quota_block(block, buffer))
            return false;

        for (u32 i = 0; i < count; ++i) {
            store32(references + low_bytes[i] * 4, block);
        }

        return true;
    }

    void quota_file::encode_entry(u8* destination, const quota_dquot& value) const {
        for (u32 i = 0; i < _entry_size; ++i) {
            destination[i] = 0;
        }

        if (_version == 0) {
            store32(destination, value.id);
            store32(destination + 4, static_cast<u32>(value.ihardlimit));
            store32(destination + 8, static_cast<u32>(value.isoftlimit));
            store32(destination + 12, static_cast<u32>(value.curinodes));
            store32(destination + 16, static_cast<u32>(value.bhardlimit));
            store32(destination + 20, static_cast<u32>(value.bsoftlimit));
            store64(destination + 24, value.curspace);
            store64(destination + 32, value.btime);
            store64(destination + 40, value.itime);

            return;
        }

        store32(destination, value.id);
        store32(destination + 4, 0);
        store64(destination + 8, value.ihardlimit);
        store64(destination + 16, value.isoftlimit);
        store64(destination + 24, value.curinodes);
        store64(destination + 32, value.bhardlimit);
        store64(destination + 40, value.bsoftlimit);
        store64(destination + 48, value.curspace);
        store64(destination + 56, value.btime);
        store64(destination + 64, value.itime);
    }

    void quota_file::decode_entry(const u8* source, quota_dquot& value) const {
        value.id = load32(source);

        if (_version == 0) {
            value.ihardlimit = load32(source + 4);
            value.isoftlimit = load32(source + 8);
            value.curinodes  = load32(source + 12);
            value.bhardlimit = load32(source + 16);
            value.bsoftlimit = load32(source + 20);
            value.curspace   = load64(source + 24);
            value.btime      = load64(source + 32);
            value.itime      = load64(source + 40);

            return;
        }

        value.ihardlimit = load64(source + 8);
        value.isoftlimit = load64(source + 16);
        value.curinodes  = load64(source + 24);
        value.bhardlimit = load64(source + 32);
        value.bsoftlimit = load64(source + 40);
        value.curspace   = load64(source + 48);
        value.btime      = load64(source + 56);
        value.itime      = load64(source + 64);
    }

    bool quota_file::read_quota_block(u32 block, void* buffer) {
        if (block >= _blocks)
            return false;

        return read_inode_bytes(static_cast<u64>(block) * quota_block_size, buffer,
                                quota_block_size);
    }

    bool quota_file::write_quota_block(u32 block, const void* buffer) {
        if (block >= max_quota_blocks)
            return false;

        return write_inode_bytes(static_cast<u64>(block) * quota_block_size, buffer,
                                 quota_block_size);
    }

    bool quota_file::allocate_quota_block(u32& logical, u64& physical) {
        if (_next_block >= max_quota_blocks) {
            logs::error("quota inode %u exceeds %u blocks",
                        static_cast<unsigned>(_inode.number),
                        static_cast<unsigned>(max_quota_blocks));

            return false;
        }

        logical = _next_block++;

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > sector_size_max) {
            logs::error("cannot allocate quota block %u for inode %u",
                        static_cast<unsigned>(logical),
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        const u32 fs_logical =
            static_cast<u32>((static_cast<u64>(logical) * quota_block_size) / block_size);

        if (!map_block(fs_logical, true, physical) || physical == 0) {
            logs::error("cannot allocate quota block %u for inode %u",
                        static_cast<unsigned>(logical),
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        return true;
    }

    bool quota_file::map_block(u32 logical, bool allocate, u64& physical) {
        if ((_inode.flags() & inode_inline_data) != 0) {
            logs::error("quota inode %u uses inline data",
                        static_cast<unsigned>(_inode.number));

            return false;
        }

        if ((_inode.flags() & inode_extents) != 0)
            return allocate
                       ? extent::map_or_alloc(_volume, _space, _inode, logical, physical)
                       : extent::map(_volume, _inode, logical, physical);

        return allocate
                   ? indirect::map_or_alloc(_volume, _space, _inode, logical, physical)
                   : indirect::map(_volume, _inode, logical, physical);
    }

    bool quota_file::read_inode_bytes(u64 offset, void* buffer, u32 length) {
        if (buffer == nullptr && length != 0)
            return false;

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > sector_size_max)
            return false;

        auto* output = static_cast<u8*>(buffer);

        u64 position  = offset;
        u32 remaining = length;
        u8  block[sector_size_max]{};

        while (remaining != 0) {
            const u32 logical  = static_cast<u32>(position / block_size);
            const u32 within   = static_cast<u32>(position % block_size);
            const u32 need     = block_size - within;
            const u32 amount   = remaining < need ? remaining : need;
            u64       physical = 0;

            if (!map_block(logical, false, physical))
                return false;

            if (physical == 0) {
                for (u32 i = 0; i < amount; ++i) {
                    output[i] = 0;
                }
            }
            else {
                if (!_volume.read_block(physical, block))
                    return false;

                for (u32 i = 0; i < amount; ++i) {
                    output[i] = block[within + i];
                }
            }

            output += amount;
            position += amount;
            remaining -= amount;
        }

        return true;
    }

    bool quota_file::write_inode_bytes(u64 offset, const void* buffer, u32 length) {
        if (buffer == nullptr && length != 0)
            return false;

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > sector_size_max)
            return false;

        const auto* input = static_cast<const u8*>(buffer);

        u64 position  = offset;
        u32 remaining = length;
        u8  block[sector_size_max]{};

        while (remaining != 0) {
            const u32 logical  = static_cast<u32>(position / block_size);
            const u32 within   = static_cast<u32>(position % block_size);
            const u32 need     = block_size - within;
            const u32 amount   = remaining < need ? remaining : need;
            u64       physical = 0;
            bool      fresh    = false;

            if (!map_block(logical, false, physical))
                return false;

            if (physical == 0) {
                fresh = true;

                if (!map_block(logical, true, physical) || physical == 0)
                    return false;
            }

            if (fresh) {
                for (u32 i = 0; i < sector_size_max; ++i) {
                    block[i] = 0;
                }
            }
            else if (!(within == 0 && amount == block_size)) {
                if (!_volume.read_block(physical, block))
                    return false;
            }

            for (u32 i = 0; i < amount; ++i) {
                block[within + i] = input[i];
            }

            if (!_volume.write_bytes(physical * static_cast<u64>(block_size), block,
                                     block_size))
                return false;

            input += amount;
            position += amount;
            remaining -= amount;
        }

        return true;
    }
} // namespace astia::ext4
