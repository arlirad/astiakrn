#pragma once

#include <astia/dev/blk/cache.hpp>
#include <astia/dev/device.hpp>
#include <astia/di/inject.hpp>

namespace astia::dev::blk {
    inline constexpr u64 ioctl_blk_scan = 0x125F;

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
    /// shared cache (cache.hpp): every device, and every open of
    /// it, sees one coherent cache with one capacity limit.
    class blkdev : public device, public di::inject {
        public:
        blkdev(const char* name, u64 size_bytes, u32 block_size)
            : device(name, dv_sync | dv_block), _size_bytes(size_bytes),
              _block_size(block_size) {}

        ~blkdev() override;

        long read(void* buffer, u32 length, u64 offset) override;
        long write(const void* buffer, u32 length, u64 offset) override;
        long submit(io::request& request) override;

        /// Write every dirty cached block of this device back to it.
        long flush() override;

        u64 size_bytes() const {
            return _size_bytes;
        }

        u32 block_size() const {
            return _block_size;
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

        bool notify_partscan();
        bool notify_published(const char* name, hw::owner_id owner);
        void notify_reconfigured(u64 old_size, u32 old_block, u64 new_size,
                                 u32 new_block);
        void notify_withdrawn(const char* name);

        bool has_partitions() const {
            return _has_partitions;
        }

        cache& cache_service() {
            return *resolve<cache>();
        }

        void set_partition_presence(bool present) {
            _has_partitions = present;
        }

        protected:
        virtual long read_blocks(void* buffer, u32 length, u64 offset) = 0;
        virtual long write_blocks(const void* buffer, u32 length, u64 offset);

        public:
        /// Largest single transfer the backend accepts, or 0 when callers
        /// should stay within one block.
        virtual u32 max_transfer() const {
            return 0;
        }

        protected:
        /// Bounds and block alignment, as a device needs them.
        long validate_request(const io::request& request) const {
            return validate(request.buffer() != nullptr || request.has_physical()
                                ? reinterpret_cast<void*>(1)
                                : nullptr,
                            request.length(), request.offset());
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
            _cache_enabled = value;
        }

        private:
        friend class cache;

        long validate_bounds(const void* buffer, u32 length, u64 offset) const;
        long validate(const void* buffer, u32 length, u64 offset) const;

        bool _cache_enabled = true;

        u64  _size_bytes;
        u32  _block_size;
        bool _has_partitions = false;
    };
} // namespace astia::dev::blk
