#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/io.hpp>

namespace astia::dev {
    class device_file;
}

namespace astia::fs {
    class file;
}

namespace astia::dev::blk {
    class blkdev;

    /// The write-back cache shared by every block device.
    ///
    /// Raw device files accept arbitrary byte ranges while the hardware
    /// underneath moves whole blocks, so the cache holds partial blocks (and
    /// the blocks behind unaligned requests) until a block is complete, the
    /// cache needs the slot, or the device is flushed.  One instance serves
    /// all devices: the capacity is the single place the memory budget is
    /// enforced, and entries are keyed by device so a device's flush never
    /// touches another's blocks.
    class cache {
        public:
        /// Coroutine view of one device through one file.  The file supplies
        /// the request queue, so a miss or a write-back can await the device
        /// instead of blocking inside submit().  Obtain it from
        /// for_device(); it is a stack handle and owns no cache state.
        class adapter {
            public:
            core::task<long> read(void* buffer, u32 length, core::cltoken token = {});
            core::task<long> write(const void* buffer, u32 length,
                                   core::cltoken token = {});

            private:
            friend class cache;

            adapter(cache& owner, blkdev* device, fs::file& target, u64 base,
                    u64 device_offset)
                : _owner(owner), _device(device), _target(target), _base(base),
                  _device_offset(device_offset) {}

            cache&    _owner;
            blkdev*   _device;
            fs::file& _target;
            u64       _base;
            u64       _device_offset;
        };

        cache()                        = default;
        cache(const cache&)            = delete;
        cache& operator=(const cache&) = delete;

        static cache& shared();

        /// Cached blocks across all devices.
        static constexpr usz capacity = 64;

        /// Adapter for one offset of a device file: resolves the physical
        /// device and offset (a partition window shifts them) and hides the
        /// resulting translation from the caller.
        adapter for_device(device_file& file, u64 file_offset);

        /// Read or write a byte range.  Aligned ranges go straight to the
        /// device after any overlapping cached block is written back;
        /// unaligned ones are merged through the cache.
        long read(blkdev& device, void* buffer, u32 length, u64 offset);
        long write(blkdev& device, const void* buffer, u32 length, u64 offset);

        /// Asynchronous submission: serve an unaligned request from the cache
        /// and flush cached blocks that overlap an aligned one.  Returns the
        /// byte count when the cache served the request, 0 when the caller
        /// must hand it to the device, and -errno on failure.  Refused from
        /// interrupt context when serving would do device I/O.
        long serve(blkdev& device, io::request& request);

        /// Write every dirty block of `device` back to it.
        long flush(blkdev& device);

        /// Write back and drop every block of `device` overlapping
        /// [offset, offset + length), so a later direct transfer cannot read
        /// a stale copy.
        long flush_overlapping(blkdev& device, u64 offset, u32 length);

        /// A device is going away: flush its blocks and forget them, so a
        /// reused address cannot alias stale data.
        void release(blkdev& device);

        /// Drop a device's blocks after its geometry changed.
        void configure(blkdev& device);

        private:
        static constexpr u64 no_block = ~u64{0};

        struct cached_block {
            blkdev* device     = nullptr;
            u64     block      = no_block;
            u8*     data       = nullptr;
            u32     block_size = 0;
            u64     stamp      = 0;
            bool    valid      = false;
            bool    dirty      = false;
            bool    busy       = false;
        };

        core::task<long> read_async(blkdev& device, void* buffer, u32 length, u64 offset,
                                    fs::file& io, u64 base, core::cltoken token);
        core::task<long> write_async(blkdev& device, const void* buffer, u32 length,
                                     u64 offset, fs::file& io, u64 base,
                                     core::cltoken token);
        core::task<long> transfer_async(blkdev& device, void* buffer, u32 length,
                                        u64 offset, bool write, fs::file& io, u64 base,
                                        core::cltoken token);
        core::task<long> acquire_async(blkdev& device, u64 index, cached_block*& entry,
                                       fs::file& io, u64 base, core::cltoken token);
        core::task<long> write_back_async(cached_block& entry, fs::file& io, u64 base,
                                          core::cltoken token);
        core::task<long> flush_overlapping_async(blkdev& device, u64 offset, u32 length,
                                                 fs::file& io, u64 base,
                                                 core::cltoken token);

        long transfer(blkdev& device, void* buffer, u32 length, u64 offset, bool write);
        long acquire(blkdev& device, u64 index, cached_block*& entry);
        long write_back(cached_block& entry);
        void drop(cached_block& entry);
        bool overlapping(blkdev& device, u64 offset, u32 length) const;

        mutable core::spinlock _lock;
        core::wait_queue       _waiters;
        cached_block           _blocks[capacity];
        u64                    _clock = 0;
    };

#ifdef ASTIA_BLK_CACHE_TEST
    /// Host-test hook: make the next `count` cache copy attempts observe an
    /// evicted entry, so the bounded-retry path is reachable deterministically.
    void force_cache_evictions(u32 count);
#endif
} // namespace astia::dev::blk
