#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/dev/blk/blkdev.hpp>

namespace astia::dev::blk {
    namespace {
        void copy_bytes(u8* destination, const u8* source, u32 length) {
            for (u32 i = 0; i < length; ++i) {
                destination[i] = source[i];
            }
        }
    } // namespace

    blkdev::~blkdev() {
        for (cached_block& entry : _cache) {
            if (entry.data != nullptr)
                delete[] entry.data;
        }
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

        const bool aligned = (offset % block_size_) == 0 && (length % block_size_) == 0;
        if (!aligned) {
            if (!cache_enabled_)
                return -EINVAL;

            return cached_transfer(buffer, length, offset, false);
        }

        const long flushed = flush_overlapping(offset, length);
        if (flushed < 0)
            return flushed;

        return read_blocks(buffer, length, offset);
    }

    long blkdev::write(const void* buffer, u32 length, u64 offset) {
        const long bounds = validate_bounds(buffer, length, offset);
        if (bounds != 0)
            return bounds;

        if (length == 0)
            return 0;

        const bool aligned = (offset % block_size_) == 0 && (length % block_size_) == 0;
        if (!aligned) {
            if (!cache_enabled_)
                return -EINVAL;

            return cached_transfer(const_cast<void*>(buffer), length, offset, true);
        }

        const long flushed = flush_overlapping(offset, length);
        if (flushed < 0)
            return flushed;

        return write_blocks(buffer, length, offset);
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
        if (!cache_enabled_)
            return 0;

        const long bounds = validate_bounds_request(request);
        if (bounds != 0)
            return bounds;

        if (request.length() == 0)
            return 0;

        const bool write = request.direction() == io::direction::output;

        void* buffer = write ? const_cast<void*>(request.buffer()) : request.buffer();

        const u64  offset  = request.offset();
        const u32  length  = request.length();
        const bool aligned = (offset % block_size_) == 0 && (length % block_size_) == 0;

        if (!aligned) {
            // The merge needs synchronous block I/O.  The ring may submit
            // from interrupt context, where waiting on the same device can
            // deadlock (its completion could only be delivered by the
            // interrupt we are in); refuse there instead of blocking.
            if (arch::cpu::in_interrupt())
                return -EAGAIN;

            return cached_transfer(buffer, length, offset, write);
        }

        const long flushed = flush_overlapping(offset, length);

        return flushed < 0 ? flushed : 0;
    }

    long blkdev::cached_transfer(void* buffer, u32 length, u64 offset, bool write) {
        auto* bytes = static_cast<u8*>(buffer);

        u32 done = 0;

        while (done < length) {
            const u64 position = offset + done;
            const u64 index    = position / block_size_;
            const u32 in_block = static_cast<u32>(position % block_size_);
            const u32 left     = length - done;
            const u32 room     = block_size_ - in_block;
            const u32 chunk    = left < room ? left : room;

            // A full block needs no read-modify-write: keep a cached copy
            // coherent and send the whole block straight to the device.
            if (write && in_block == 0 && chunk == block_size_) {
                const long flushed = flush_overlapping(position, chunk);
                if (flushed < 0)
                    return done == 0 ? flushed : static_cast<long>(done);

                const long written = write_blocks(bytes + done, chunk, position);
                if (written < 0)
                    return done == 0 ? written : static_cast<long>(done);

                done += chunk;

                continue;
            }

            cached_block* entry = nullptr;

            const long pinned = pin_block(index, entry);

            if (pinned < 0)
                return done == 0 ? pinned : static_cast<long>(done);

            if (write)
                copy_bytes(entry->data + in_block, bytes + done, chunk);
            else
                copy_bytes(bytes + done, entry->data + in_block, chunk);

            unpin_block(entry, write);

            // Keep the cache write-through: a partial block is merged and
            // immediately written back, so no stale copy outlives the
            // operation that produced it.
            if (write) {
                const long flushed = flush_overlapping(position, chunk);
                if (flushed < 0)
                    return done == 0 ? flushed : static_cast<long>(done);
            }

            done += chunk;
        }

        return static_cast<long>(length);
    }

    long blkdev::pin_block(u64 index, cached_block*& entry) {
        while (true) {
            enum class step : u8 { none, load, write_back };

            step          todo   = step::none;
            cached_block* target = nullptr;

            {
                arch::interrupt_spinlock_guard guard(_cache_lock);

                cached_block* found = nullptr;

                for (cached_block& candidate : _cache) {
                    if (candidate.block == index && (candidate.valid || candidate.busy)) {
                        found = &candidate;

                        break;
                    }
                }

                if (found != nullptr && !found->busy) {
                    found->stamp = ++_cache_clock;

                    ++found->pins;

                    entry = found;

                    return 0;
                }

                if (found == nullptr) {
                    cached_block* victim = nullptr;

                    for (cached_block& candidate : _cache) {
                        if (candidate.busy || candidate.pins != 0)
                            continue;

                        if (victim == nullptr || candidate.stamp < victim->stamp)
                            victim = &candidate;
                    }

                    if (victim != nullptr) {
                        if (victim->data == nullptr) {
                            victim->data = new u8[block_size_];

                            if (victim->data == nullptr)
                                return -ENOMEM;
                        }

                        if (victim->valid && victim->dirty) {
                            victim->busy = true;
                            target       = victim;
                            todo         = step::write_back;
                        }
                        else {
                            victim->block = index;
                            victim->valid = false;
                            victim->dirty = false;
                            victim->busy  = true;
                            target        = victim;
                            todo          = step::load;
                        }
                    }
                }
            }

            if (todo == step::write_back) {
                const long result =
                    write_blocks(target->data, block_size_, target->block * block_size_);

                arch::interrupt_spinlock_guard guard(_cache_lock);

                target->busy = false;

                // A failed write-back keeps the block dirty: it is still the
                // only copy of the data and the next flush must retry it.
                if (result < 0)
                    return result;

                target->valid = false;
                target->dirty = false;
                target->block = no_block;

                continue;
            }

            if (todo == step::load) {
                const long result =
                    read_blocks(target->data, block_size_, index * block_size_);

                arch::interrupt_spinlock_guard guard(_cache_lock);

                if (result >= 0) {
                    target->valid = true;
                    target->dirty = false;
                    target->stamp = ++_cache_clock;

                    ++target->pins;

                    entry = target;
                }
                else {
                    target->block = no_block;
                }

                target->busy = false;

                if (result < 0)
                    return result;

                return 0;
            }

            asm volatile("pause");
        }
    }

    void blkdev::unpin_block(cached_block* entry, bool dirty) {
        arch::interrupt_spinlock_guard guard(_cache_lock);

        if (dirty)
            entry->dirty = true;

        if (entry->pins != 0)
            --entry->pins;
    }

    long blkdev::flush_overlapping(u64 offset, u32 length) {
        if (!cache_enabled_ || length == 0)
            return 0;

        const u64 first = offset / block_size_;
        const u64 last  = (offset + length - 1) / block_size_;

        while (true) {
            cached_block* target = nullptr;

            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(_cache_lock);

                for (cached_block& entry : _cache) {
                    if (!(entry.valid || entry.busy) || entry.block < first ||
                        entry.block > last)
                        continue;

                    if (entry.busy || entry.pins != 0) {
                        wait = true;

                        continue;
                    }

                    if (entry.dirty) {
                        entry.busy = true;
                        target     = &entry;

                        break;
                    }

                    entry.valid = false;
                    entry.block = no_block;
                }

                if (target == nullptr && !wait)
                    return 0;
            }

            if (target == nullptr) {
                asm volatile("pause");

                continue;
            }

            const long result =
                write_blocks(target->data, block_size_, target->block * block_size_);

            arch::interrupt_spinlock_guard guard(_cache_lock);

            target->busy = false;

            if (result < 0)
                return result;

            target->valid = false;
            target->dirty = false;
            target->block = no_block;
        }
    }

    void blkdev::configure_geometry(u64 size_bytes, u32 block_size) {
        if (block_size != block_size_) {
            (void) flush();

            arch::interrupt_spinlock_guard guard(_cache_lock);

            for (cached_block& entry : _cache) {
                entry.block = no_block;
                entry.valid = false;
                entry.dirty = false;
            }
        }

        size_bytes_ = size_bytes;
        block_size_ = block_size;
    }

    long blkdev::flush() {
        if (!cache_enabled_)
            return 0;

        while (true) {
            cached_block* target = nullptr;

            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(_cache_lock);

                for (cached_block& entry : _cache) {
                    if (!entry.valid || !entry.dirty)
                        continue;

                    if (entry.busy || entry.pins != 0) {
                        wait = true;

                        continue;
                    }

                    entry.busy = true;
                    target     = &entry;

                    break;
                }

                if (target == nullptr && !wait)
                    return 0;
            }

            if (target == nullptr) {
                asm volatile("pause");

                continue;
            }

            const long result =
                write_blocks(target->data, block_size_, target->block * block_size_);

            arch::interrupt_spinlock_guard guard(_cache_lock);

            target->busy = false;

            if (result < 0)
                return result;

            target->valid = false;
            target->dirty = false;
            target->block = no_block;
        }
    }
} // namespace astia::dev::blk
