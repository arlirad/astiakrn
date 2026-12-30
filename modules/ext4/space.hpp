#pragma once

#include "disk.hpp"

namespace astia::ext4 {
    /// Number of inode numbers that belong to `group`; a tail group may be
    /// partial because `s_inodes_count` need not cover every group slot.
    inline u32 group_inode_count(u32 group, u32 per_group, u32 total) {
        const u64 first = static_cast<u64>(group) * per_group;
        if (first >= total)
            return 0;

        const u64 remaining = total - first;

        return static_cast<u32>(remaining < per_group ? remaining : per_group);
    }

    class space {
        public:
        explicit space(volume& v);

        bool alloc_block(u64& block);
        bool alloc_block_run(u64& block, u32 count);
        bool alloc_block_in_group(u32 group, u64& block);
        bool free_block(u64 block);
        /// Free the allocation unit that holds `block`, reporting whether the
        /// unit was still allocated.  An already-free unit is not an error, so
        /// a truncate that visits the same cluster through two extents frees it
        /// once.
        bool release_block(u64 block, bool& released);

        bool             alloc_inode(node_type_sync type, inode_record& out);
        bool             free_inode(inode_record& node);
        core::task<bool> alloc_block_async(u64& block, core::cltoken token = {});
        core::task<bool> alloc_block_in_group_async(u32 group, u64& block,
                                                    core::cltoken token = {});
        core::task<bool> release_block_async(u64 block, bool& released,
                                             core::cltoken token = {});
        core::task<bool> free_block_async(u64 block, core::cltoken token = {});
        core::task<bool> alloc_inode_async(node_type_sync type, inode_record& out,
                                           core::cltoken token = {});
        core::task<bool> free_inode_async(inode_record& node, core::cltoken token = {});

        bool flush();

        private:
        /// Rotors so a scan after a success starts from the group that just
        /// served it instead of block/group zero.  A nearly full filesystem
        /// otherwise re-reads every earlier group's descriptor and bitmap on
        /// each allocation.
        u32  alloc_group(bool inode_group);
        void note_group(bool inode_group, u32 group);

        volume& _v;
        u32     _block_group = 0;
        u32     _inode_group = 0;
    };
} // namespace astia::ext4
