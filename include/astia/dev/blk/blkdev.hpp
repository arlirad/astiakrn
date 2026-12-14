#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/dev/device.hpp>

namespace astia::dev::blk {
    /// Block device with a small write-back cache over read_blocks()/
    /// write_blocks().
    ///
    /// Raw device files accept arbitrary byte ranges, while the hardware
    /// underneath moves whole blocks.  The cache keeps partial blocks (and the
    /// blocks behind unaligned requests) until a block is complete, the cache
    /// needs the slot, or the device is flushed.
    class blkdev : public device {
        public:
        constexpr blkdev(const char* name, u64 size_bytes, u32 block_size)
            : device(name, dv_sync | dv_block), size_bytes_(size_bytes),
              block_size_(block_size) {}

        ~blkdev() override;

        long read(void* buffer, u32 length, u64 offset) override;
        long write(const void* buffer, u32 length, u64 offset) override;
        long submit(io::request& request) override;

        /// Write every dirty cached block back to the device.
        long flush() override;

        u64 size_bytes() const {
            return size_bytes_;
        }

        u32 block_size() const {
            return block_size_;
        }

        /// Flushes and drops cached blocks when the block size changes, so a
        /// cached block is never reinterpreted under a new geometry.
        void configure_geometry(u64 size_bytes, u32 block_size);

        protected:
        virtual long read_blocks(void* buffer, u32 length, u64 offset) = 0;
        virtual long write_blocks(const void* buffer, u32 length, u64 offset);

        protected:
        /// Bounds and block alignment, as a device needs them.
        long validate_request(const io::request& request) const {
            return validate(request.buffer(), request.length(), request.offset());
        }

        /// Bounds only: a request the cache can serve byte-wise does not have
        /// to be block aligned.
        long validate_bounds_request(const io::request& request) const {
            return validate_bounds(request.buffer(), request.length(), request.offset());
        }

        /// Cache layer for asynchronous submission: serves unaligned requests
        /// from the cache and flushes cached blocks that overlap an aligned
        /// one.  Returns the byte count when the cache served the request, 0
        /// when the caller must hand it to the device, and -errno on failure.
        long serve_cached(io::request& request);

        /// A window device forwards to a parent that already caches; it must
        /// not cache twice.
        void enable_cache(bool value) {
            cache_enabled_ = value;
        }

        private:
        static constexpr usz cache_capacity = 32;
        static constexpr u64 no_block       = ~u64{0};

        struct cached_block {
            u64  block = no_block;
            u8*  data  = nullptr;
            u64  stamp = 0;
            u32  pins  = 0;
            bool valid = false;
            bool dirty = false;
            bool busy  = false;
        };

        long validate_bounds(const void* buffer, u32 length, u64 offset) const;
        long validate(const void* buffer, u32 length, u64 offset) const;
        long cached_transfer(void* buffer, u32 length, u64 offset, bool write);
        long pin_block(u64 index, cached_block*& entry);
        void unpin_block(cached_block* entry, bool dirty);
        long flush_overlapping(u64 offset, u32 length);

        cached_block   _cache[cache_capacity];
        core::spinlock _cache_lock;
        u64            _cache_clock   = 0;
        bool           cache_enabled_ = true;

        u64 size_bytes_;
        u32 block_size_;
    };
} // namespace astia::dev::blk
