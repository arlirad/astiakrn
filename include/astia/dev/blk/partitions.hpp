#pragma once

#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/mm/share.hpp>

namespace astia::dev::blk {
    /// Emitted after a whole block device node is registered.
    struct blkdev_published {
        using handler = void (*)(blkdev&, const char*, hw::owner_id);

        inline static constexpr bool fanout = true;
        inline static constexpr bool async  = false;

        static void invoke(handler call, blkdev& block, const char* name,
                           hw::owner_id owner) {
            call(block, name, owner);
        }
    };

    /// Emitted after a block device's geometry has changed.
    struct blkdev_reconfigured {
        using handler = void (*)(blkdev&, u64, u32, u64, u32);

        inline static constexpr bool fanout = true;
        inline static constexpr bool async  = false;

        static void invoke(handler call, blkdev& block, u64 old_size, u32 old_block,
                           u64 new_size, u32 new_block) {
            call(block, old_size, old_block, new_size, new_block);
        }
    };

    /// Requests a fresh partition table scan for one whole block device.
    struct blkdev_partscan {
        using handler = void (*)(blkdev&);

        inline static constexpr bool fanout = true;
        inline static constexpr bool async  = false;

        static void invoke(handler call, blkdev& block) {
            call(block);
        }
    };

    /// Emitted before a whole block device is removed.
    struct blkdev_withdrawn {
        using handler = void (*)(blkdev&, const char*);

        inline static constexpr bool fanout = true;
        inline static constexpr bool async  = false;

        static void invoke(handler call, blkdev& block, const char* name) {
            call(block, name);
        }
    };

    /// One primary or GPT partition, in bytes.
    struct partition_entry {
        u64 offset = 0;
        u64 size   = 0;
    };

    inline constexpr u32 max_partitions = 16;

    /// BLKSCAN: re-read the partition table and replace the published pN
    /// nodes.  Partitions must not be mounted while this runs.
    inline constexpr u64 ioctl_blk_scan = 0x125F;

    /// Parse the partition table of `parent` (MBR, or GPT when the MBR
    /// carries a protective entry).  Returns the number of entries stored.
    u32 scan_partitions(blkdev& parent, partition_entry* entries, u32 capacity);

    /// A thin block-device window: reads and writes are shifted by `offset`
    /// into the parent, while asynchronous requests are translated once and
    /// then forwarded through the parent's own submission path.
    class partition final : public blkdev {
        public:
        partition(blkdev& parent, u64 offset, u64 size)
            : blkdev("partition", size, parent.block_size()), _parent(parent),
              _offset(offset) {
            enable_cache(false);
        }

        physical_location locate(u64 offset) override {
            if (offset > ~u64{0} - _offset)
                return {};

            return _parent.locate(_offset + offset);
        }

        u32 poll(u32 events, u32 flags) override {
            return _parent.poll(events, flags);
        }

        long flush() override {
            return _parent.flush();
        }

        long ioctl(u64 request, void* argp, usz size) override {
            return _parent.ioctl(request, argp, size);
        }

        long submit(io::request& request) override {
            // Only the first submission carries a partition-relative offset.
            // A parked re-drive already holds the translated parent offset and
            // must not be validated against the partition's own size again.
            if (!request.device().offset_applied) {
                // Byte-granular requests are legal here: the parent's cache
                // serves them, so only the partition bounds matter.
                const long valid = validate_bounds_request(request);
                if (valid != 0)
                    return valid;

                if (!request.apply_device_offset(_offset))
                    return -EINVAL;
            }

            return _parent.submit(request);
        }

        protected:
        long read_blocks(void* buffer, u32 length, u64 offset) override {
            if (offset > ~u64{0} - _offset)
                return -EINVAL;

            return _parent.read(buffer, length, _offset + offset);
        }

        long write_blocks(const void* buffer, u32 length, u64 offset) override {
            if (offset > ~u64{0} - _offset)
                return -EINVAL;

            return _parent.write(buffer, length, _offset + offset);
        }

        private:
        blkdev& _parent;
        u64     _offset;
    };

    /// Owns the partition devices and their /dev nodes for one whole disk.
    /// Drivers call publish() after registering the whole-disk node and
    /// withdraw() before tearing the disk down.
    class partition_set {
        public:
        partition_set() = default;

        ~partition_set() {
            withdraw();
        }

        partition_set(const partition_set&)            = delete;
        partition_set& operator=(const partition_set&) = delete;

        bool publish(blkdev& parent, const char* base_name, hw::owner_id owner);
        bool rescan();
        void withdraw();

        u32 count() const {
            return _count;
        }

        private:
        bool populate();
        void withdraw_nodes();

        struct slot {
            mm::shptr<partition>   block;
            mm::shptr<device_file> file;
            fs::device_node_handle node{};
            char                   name[40]{};
        };

        slot         _slots[max_partitions]{};
        u32          _count  = 0;
        blkdev*      _parent = nullptr;
        hw::owner_id _owner{};
        char         _base[40]{};
        bool         _bound = false;
    };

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

        u32 count() const {
            return _count;
        }

        private:
        static constexpr u32 max_devices = 16;

        struct slot {
            blkdev*       parent = nullptr;
            partition_set partitions{};
        };

        slot _slots[max_devices]{};
        u32  _count = 0;
    };
} // namespace astia::dev::blk
