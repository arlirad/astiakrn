#include <astia/api/errno.h>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/blk/cache.hpp>
#include <astia/dev/blk/partitions.hpp>
#include <astia/di/context.hpp>

namespace astia::dev::blk {
    void blkdev::bind_context(di::context& context) {
        context_ = &context;
    }

    bool blkdev::notify_partscan() {
        bool result = false;

        if (context_ != nullptr)
            context_->get<evt::mediator>()->notify<blkdev_partscan>(*this, result);

        return result;
    }

    bool blkdev::notify_published(const char* name, hw::owner_id owner) {
        bool result = false;

        if (context_ != nullptr)
            context_->get<evt::mediator>()->notify<blkdev_published>(*this, name, owner,
                                                                     result);

        return result;
    }

    void blkdev::notify_reconfigured(u64 old_size, u32 old_block, u64 new_size,
                                     u32 new_block) {
        if (context_ != nullptr)
            context_->get<evt::mediator>()->notify<blkdev_reconfigured>(
                *this, old_size, old_block, new_size, new_block);
    }

    void blkdev::notify_withdrawn(const char* name) {
        if (context_ != nullptr)
            context_->get<evt::mediator>()->notify<blkdev_withdrawn>(*this, name);
    }

    blkdev::~blkdev() {
        cache::shared().release(*this);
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

        return cache::shared().read(*this, buffer, length, offset);
    }

    long blkdev::write(const void* buffer, u32 length, u64 offset) {
        const long bounds = validate_bounds(buffer, length, offset);
        if (bounds != 0)
            return bounds;

        if (length == 0)
            return 0;

        return cache::shared().write(*this, buffer, length, offset);
    }

    long blkdev::submit(io::request& request) {
        if (request.uncached()) {
            // The cache's own block I/O: go straight to the raw transfer so
            // it can never re-enter the cache that issued it.
            const long result =
                request.direction() == io::direction::input
                    ? read_blocks(request.buffer(), request.length(), request.offset())
                    : write_blocks(request.buffer(), request.length(), request.offset());
            if (result == 0)
                request.complete(true);

            return result;
        }

        const long served = serve_cached(request);
        if (served != 0)
            return served;

        const long valid = validate_request(request);
        if (valid != 0)
            return valid;

        return device::submit(request);
    }

    long blkdev::serve_cached(io::request& request) {
        return cache::shared().serve(*this, request);
    }

    long blkdev::flush() {
        return cache::shared().flush(*this);
    }

    void blkdev::configure_geometry(u64 size_bytes, u32 block_size) {
        const u64 old_size  = size_bytes_;
        const u32 old_block = block_size_;

        if (block_size != block_size_)
            cache::shared().configure(*this);

        size_bytes_ = size_bytes;
        block_size_ = block_size;

        notify_reconfigured(old_size, old_block, size_bytes, block_size);
    }
} // namespace astia::dev::blk
