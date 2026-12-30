#pragma once

#include "disk.hpp"
#include "space.hpp"

namespace astia::ext4 {
    class extent {
        public:
        static bool map(volume& v, const inode_record& node, u32 logical, u64& physical);
        static core::task<bool> map_async(volume& v, const inode_record& node,
                                          u32 logical, u64& physical,
                                          core::cltoken token = {});
        static core::task<bool> map_or_alloc_async(volume& v, space& alloc,
                                                   inode_record& node, u32 logical,
                                                   u64&          physical,
                                                   core::cltoken token = {});
        static core::task<bool> truncate_async(volume& v, space& alloc,
                                               inode_record& node, u64 new_size,
                                               core::cltoken token = {});
        static core::task<bool> free_all_async(volume& v, space& alloc,
                                               inode_record& node,
                                               core::cltoken token = {});
        static u64              next_physical(const inode_record& node);
        static bool map_or_alloc(volume& v, space& alloc, inode_record& node, u32 logical,
                                 u64& physical);
        static bool map_or_alloc_run(volume& v, space& alloc, inode_record& node,
                                     u32 logical, u32 count, u64& physical);
        static bool truncate(volume& v, space& alloc, inode_record& node, u64 new_size);
        static bool free_all(volume& v, space& alloc, inode_record& node);
        static u64  max_blocks(const volume& v, const inode_record& node);
    };
} // namespace astia::ext4
