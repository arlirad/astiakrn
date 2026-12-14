#include <astia/api/errno.h>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/blk/block_cache.hpp>

namespace astia::dev::blk {
    blkdev::~blkdev() {
        block_cache::shared().release(*this);
    }

    long blkdev::write_blocks(const void*, u32, u64) {
        return -EROFS;
    }

    long blkdev::validate_bounds(const void* buffer, u32 length, u64 offset) const {
        if (block_size_ == 0 || (buffer == nullptr && length != 0))
            return -EINVAL;

        if (offset > size_bytes_ || length > size_bytes_ - offset)
            return -EINVAL;

        return 0;
    }

    long blkdev::validate(const void* buffer, u32 length, u64 offset) const {
        const long bounds = validate_bounds(buffer, length, offset);
        if (bounds != 0)
            return bounds;

        if ((offset % block_size_) != 0 || (length % block_size_) != 0)
            return -EINVAL;

        return 0;
    }

    long blkdev::read(void* buffer, u32 length, u64 offset) {
        const long bounds = validate_bounds(buffer, length, offset);
        if (bounds != 0)
            return bounds;

        if (length == 0)
            return 0;

        return block_cache::shared().read(*this, buffer, length, offset);
    }

    long blkdev::write(const void* buffer, u32 length, u64 offset) {
        const long bounds = validate_bounds(buffer, length, offset);
        if (bounds != 0)
            return bounds;

        if (length == 0)
            return 0;

        return block_cache::shared().write(*this, buffer, length, offset);
    }

    long blkdev::submit(io::request& request) {
        const long served = serve_cached(request);
        if (served != 0)
            return served;

        const long valid = validate_request(request);
        if (valid != 0)
            return valid;

        return device::submit(request);
    }

    long blkdev::serve_cached(io::request& request) {
        return block_cache::shared().serve(*this, request);
    }

    long blkdev::flush() {
        return block_cache::shared().flush(*this);
    }

    void blkdev::configure_geometry(u64 size_bytes, u32 block_size) {
        if (block_size != block_size_)
            block_cache::shared().configure(*this);

        size_bytes_ = size_bytes;
        block_size_ = block_size;
    }
} // namespace astia::dev::blk
