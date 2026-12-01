#pragma once

#include "disk.hpp"
#include "space.hpp"

namespace astia::ext4 {
    enum class quota_type : u8 {
        user,
        group,
        project,
    };

    u32 quota_inode_number(const volume& v, quota_type type);

    struct quota_dquot {
        u32 id         = 0;
        u64 curspace   = 0;
        u64 curinodes  = 0;
        u64 ihardlimit = 0;
        u64 isoftlimit = 0;
        u64 bhardlimit = 0;
        u64 bsoftlimit = 0;
        u64 btime      = 0;
        u64 itime      = 0;
    };

    class quota_file {
        public:
        quota_file(volume& v, space& alloc, inode_record& inode);

        bool open();
        using visit_fn = bool (*)(void*, const quota_dquot&);
        bool scan(visit_fn visit, void* context);
        bool rebuild(const quota_dquot* entries, u32 count);
        u32  required_blocks(const quota_dquot* entries, u32 count) const;
        bool grow(u32 blocks);

        bool read_inode_bytes(u64 offset, void* buffer, u32 length);
        bool write_inode_bytes(u64 offset, const void* buffer, u32 length);

        quota_type type() const {
            return _type;
        }

        private:
        static constexpr u32 quota_block_size = 1024;
        static constexpr u32 tree_depth       = 4;
        static constexpr u32 tree_offset      = 1;
        static constexpr u32 leaf_header_size = 16;
        static constexpr u32 node_references  = 256;
        static constexpr u32 entry_v2r0_size  = 48;
        static constexpr u32 entry_v2r1_size  = 72;
        static constexpr u32 max_quota_blocks = 65536;
        static constexpr u32 max_leaf_entries = 21;
        static constexpr u32 max_leaf_pending = max_leaf_entries;

        bool read_quota_block(u32 block, void* buffer);
        bool write_quota_block(u32 block, const void* buffer);
        bool map_block(u32 logical, bool allocate, u64& physical);
        bool allocate_quota_block(u32& logical, u64& physical);

        bool scan_node(u32 block, u32 depth, visit_fn visit, void* context);
        bool scan_leaf(u32 block, visit_fn visit, void* context);
        bool mark_visited(u32 block);

        u32  tree_blocks(const quota_dquot* entries, u32 count, u32 depth) const;
        bool build_node(const quota_dquot* entries, u32 count, u32 depth, u32 block);
        bool build_leaf(const quota_dquot* entries, u32 count, u8* references);
        bool emit_leaf(const quota_dquot* entries, const u32* low_bytes, u32 count,
                       u8* references);
        void encode_entry(u8* destination, const quota_dquot& value) const;
        void decode_entry(const u8* source, quota_dquot& value) const;

        volume&       _volume;
        space&        _space;
        inode_record& _inode;

        u8         _visited[max_quota_blocks / 8]{};
        u32        _blocks     = 0;
        u32        _free_blk   = 0;
        u32        _free_entry = 0;
        u32        _bgrace     = 0;
        u32        _igrace     = 0;
        u32        _flags      = 0;
        u32        _version    = 0;
        u32        _entry_size = 0;
        u32        _capacity   = 0;
        u32        _next_block = 0;
        quota_type _type       = quota_type::user;
        bool       _opened     = false;
    };
} // namespace astia::ext4
