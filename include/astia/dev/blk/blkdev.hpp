#pragma once

#include <astia/dev/device.hpp>

namespace astia::dev::blk {
    class blkdev;

    /// A device and an offset within it, after window translation.
    struct physical_location {
        blkdev* device = nullptr;
        u64     offset = 0;
    };

    /// Block device over read_blocks()/write_blocks().
    ///
    /// Raw device files accept arbitrary byte ranges while the hardware
    /// underneath moves whole blocks.  The byte-range merging lives in the
    /// shared block_cache (block_cache.hpp): every device, and every open of
    /// it, sees one coherent cache with one capacity limit.
    class blkdev : public device {
        public:
        constexpr blkdev(const char* name, u64 size_bytes, u32 block_size)
            : device(name, dv_sync | dv_block), size_bytes_(size_bytes),
              block_size_(block_size) {}

        ~blkdev() override;

        long read(void* buffer, u32 length, u64 offset) override;
        long write(const void* buffer, u32 length, u64 offset) override;
        long submit(io::request& request) override;

        /// Write every dirty cached block of this device back to it.
        long flush() override;

        u64 size_bytes() const {
            return size_bytes_;
        }

        u32 block_size() const {
            return block_size_;
        }

        /// Where an offset really lives: the device that performs the I/O
        /// and the offset within it.  A window device adds its shift, so cache
        /// keys and limits apply once, at the physical device.
        virtual physical_location locate(u64 offset) {
            return {this, offset};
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
        friend class block_cache;

        long validate_bounds(const void* buffer, u32 length, u64 offset) const;
        long validate(const void* buffer, u32 length, u64 offset) const;

        bool cache_enabled_ = true;

        u64 size_bytes_;
        u32 block_size_;
    };
} // namespace astia::dev::blk
