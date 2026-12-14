#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/io.hpp>

namespace astia::dev::blk {
    class blkdev;

    /// The aligned block I/O a cache miss or write-back needs.  The file that
    /// runs the cache coroutine provides it, so the transfer can await the
    /// device queue instead of blocking inside submit().
    class block_io {
        public:
        virtual ~block_io() = default;

        virtual core::task<i64> read_block(void* buffer, u32 length, u64 offset,
                                           core::cltoken token)  = 0;
        virtual core::task<i64> write_block(const void* buffer, u32 length, u64 offset,
                                            core::cltoken token) = 0;
    };

    /// The write-back cache shared by every block device.
    ///
    /// Raw device files accept arbitrary byte ranges while the hardware
    /// underneath moves whole blocks, so the cache holds partial blocks (and
    /// the blocks behind unaligned requests) until a block is complete, the
    /// cache needs the slot, or the device is flushed.  One instance serves
    /// all devices: the capacity is the single place the memory budget is
    /// enforced, and entries are keyed by device so a device's flush never
    /// touches another's blocks.
    class block_cache {
        public:
        block_cache()                              = default;
        block_cache(const block_cache&)            = delete;
        block_cache& operator=(const block_cache&) = delete;

        static block_cache& shared();

        /// Cached blocks across all devices.
        static constexpr usz capacity = 64;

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

        /// Coroutine forms used by the file path: the same byte-range
        /// merging, but a miss or write-back is awaited through `io` instead
        /// of blocking inside submit().
        core::task<long> read_async(blkdev& device, void* buffer, u32 length, u64 offset,
                                    block_io& io, core::cltoken token);
        core::task<long> write_async(blkdev& device, const void* buffer, u32 length,
                                     u64 offset, block_io& io, core::cltoken token);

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

        long transfer(blkdev& device, void* buffer, u32 length, u64 offset, bool write);
        long acquire(blkdev& device, u64 index, cached_block*& entry);
        bool overlapping(blkdev& device, u64 offset, u32 length) const;

        core::task<long> transfer_async(blkdev& device, void* buffer, u32 length,
                                        u64 offset, bool write, block_io& io,
                                        core::cltoken token);
        core::task<long> acquire_async(blkdev& device, u64 index, cached_block*& entry,
                                       block_io& io, core::cltoken token);
        core::task<long> flush_overlapping_async(blkdev& device, u64 offset, u32 length,
                                                 block_io& io, core::cltoken token);
        core::task<long> write_back_async(cached_block& entry, block_io& io,
                                          core::cltoken token);
        long             write_back(cached_block& entry);
        void             drop(cached_block& entry);

        mutable core::spinlock _lock;
        core::wait_queue       _waiters;
        cached_block           _blocks[capacity];
        u64                    _clock = 0;
    };
} // namespace astia::dev::blk
