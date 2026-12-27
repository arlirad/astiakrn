#pragma once

#include <astia/dev/blk/partitions.hpp>

namespace astia::dev::blk {
    /// Manages partition sets for all published whole block devices.
    class partitioner {
        public:
        partitioner() = default;

        ~partitioner() {
            withdraw_all();
        }

        partitioner(const partitioner&)            = delete;
        partitioner& operator=(const partitioner&) = delete;

        bool publish(blkdev& parent, const char* base_name, hw::owner_id owner);
        bool rescan(blkdev& parent);
        bool withdraw(blkdev& parent);
        void withdraw_all();

        u32 count(const blkdev& parent) const;

        private:
        struct slot {
            blkdev*       parent = nullptr;
            partition_set partitions{};
            slot*         next = nullptr;
        };

        slot* _head  = nullptr;
        u32   _count = 0;
    };
} // namespace astia::dev::blk
