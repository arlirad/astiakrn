#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/blk/cache.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs/file.hpp>

#include <new>

namespace astia::dev::blk {
    namespace {
        /// Bounded retries when a cache entry keeps being evicted under a
        /// transfer: never spin forever on a livelock.  Generous enough for
        /// ordinary contention between threads sharing a block.
        constexpr u32 max_acquire_attempts = 64;
    } // namespace

#ifdef ASTIA_BLK_CACHE_TEST
    namespace {
        u32 forced_evictions = 0;
    }

    void force_cache_evictions(u32 count) {
        forced_evictions = count;
    }
#endif
    namespace {
        void copy_bytes(u8* destination, const u8* source, u32 length) {
            for (u32 i = 0; i < length; ++i) {
                destination[i] = source[i];
            }
        }

    } // namespace

    namespace {
        core::task<i64> submit_block_read(fs::file& target, u64 base, void* buffer,
                                          u32 length, u64 offset, core::cltoken token) {
            if (offset < base)
                co_return static_cast<i64>(-EINVAL);

            fs::buffer_at entry{buffer, length, offset - base};

            auto result = co_await fs::submit_read_batch(
                target, span<const fs::buffer_at>(&entry, 1), token, false, nullptr,
                true);

            if (!result)
                co_return static_cast<i64>(error_errno(result.error));

            co_return result.value;
        }

        core::task<i64> submit_block_write(fs::file& target, u64 base, const void* buffer,
                                           u32 length, u64 offset, core::cltoken token) {
            if (offset < base)
                co_return static_cast<i64>(-EINVAL);

            fs::buffer_at entry{const_cast<void*>(buffer), length, offset - base};

            auto result = co_await fs::submit_write_batch(
                target, span<const fs::buffer_at>(&entry, 1), token, false, nullptr,
                true);

            if (!result)
                co_return static_cast<i64>(error_errno(result.error));

            co_return result.value;
        }
    } // namespace

    long cache::read(blkdev& device, void* buffer, u32 length, u64 offset) {
        const u32 block_size = device.block_size();
        if (block_size == 0)
            return -EINVAL;

        const bool aligned = (offset % block_size) == 0 && (length % block_size) == 0;

        // The merge and the write-back do synchronous block I/O.  Interrupt
        // context cannot wait for a completion it may have to deliver
        // itself; refuse there instead of blocking.
        if (arch::cpu::in_interrupt() &&
            (!aligned || overlapping(device, offset, length)))
            return -EAGAIN;

        if (aligned) {
            const long flushed = flush_overlapping(device, offset, length);
            if (flushed < 0)
                return flushed;

            return device.read_blocks(buffer, length, offset);
        }

        if (!device._cache_enabled)
            return -EINVAL;

        return transfer(device, buffer, length, offset, false);
    }

    long cache::write(blkdev& device, const void* buffer, u32 length, u64 offset) {
        const u32 block_size = device.block_size();
        if (block_size == 0)
            return -EINVAL;

        const bool aligned = (offset % block_size) == 0 && (length % block_size) == 0;

        // As in read(): no synchronous device I/O from interrupt context.
        if (arch::cpu::in_interrupt() &&
            (!aligned || overlapping(device, offset, length)))
            return -EAGAIN;

        if (aligned) {
            const long flushed = flush_overlapping(device, offset, length);
            if (flushed < 0)
                return flushed;

            return device.write_blocks(buffer, length, offset);
        }

        if (!device._cache_enabled)
            return -EINVAL;

        return transfer(device, const_cast<void*>(buffer), length, offset, true);
    }

    bool cache::overlapping(blkdev& device, u64 offset, u32 length) const {
        const u32 block_size = device.block_size();

        if (block_size == 0 || length == 0)
            return false;

        const u64 first = offset / block_size;
        const u64 last  = (offset + length - 1) / block_size;

        arch::interrupt_spinlock_guard guard(_lock);

        for (const cached_block& entry : _blocks) {
            if (entry.device == &device && (entry.valid || entry.busy) &&
                entry.block >= first && entry.block <= last)
                return true;
        }

        return false;
    }

    long cache::serve(blkdev& device, io::request& request) {
        // The cache's own block I/O must not re-enter it: the entry it is
        // loading or writing back is busy and would spin forever.
        if (request.uncached() || !device._cache_enabled)
            return 0;

        const u32 block_size = device.block_size();
        if (block_size == 0)
            return -EINVAL;

        if (request.length() == 0)
            return 0;

        const bool write = request.direction() == io::direction::output;

        void* buffer = write ? const_cast<void*>(request.buffer()) : request.buffer();

        const u64  offset  = request.offset();
        const u32  length  = request.length();
        const bool aligned = (offset % block_size) == 0 && (length % block_size) == 0;

        // submit() must not block, and both the read-modify-write merge and
        // the write-back of overlapping dirty blocks do synchronous device
        // I/O.  From interrupt context, refuse instead of deadlocking on a
        // completion this context may be the only one able to deliver.
        if (arch::cpu::in_interrupt()) {
            if (!aligned || overlapping(device, offset, length))
                return -EAGAIN;

            return 0;
        }

        if (aligned) {
            const long flushed = flush_overlapping(device, offset, length);

            return flushed < 0 ? flushed : 0;
        }

        return transfer(device, buffer, length, offset, write);
    }

    long cache::transfer(blkdev& device, void* buffer, u32 length, u64 offset,
                         bool write) {
        auto* bytes = static_cast<u8*>(buffer);

        const u32 block_size = device.block_size();

        u32 done = 0;

        // Accumulated across the whole transfer: a retry must not reset it,
        // or a cache entry evicted under us every iteration spins forever.
        u32 attempts = 0;

        while (done < length) {
            const u64 position = offset + done;
            const u64 index    = position / block_size;
            const u32 in_block = static_cast<u32>(position % block_size);
            const u32 left     = length - done;
            const u32 room     = block_size - in_block;
            const u32 chunk    = left < room ? left : room;

            // A full block needs no read-modify-write: drop overlapping
            // copies and send the whole block straight to the device.
            if (write && in_block == 0 && chunk == block_size) {
                const long flushed = flush_overlapping(device, position, chunk);

                // A positive return means "satisfied, done": never report a
                // partial transfer as a short success - the caller cannot
                // tell it from backpressure and the data may not be durable.
                if (flushed < 0)
                    return flushed;

                const long written = device.write_blocks(bytes + done, chunk, position);
                if (written < 0)
                    return written;

                done += chunk;

                continue;
            }

            cached_block* entry = nullptr;

            const long loaded = acquire(device, index, entry);
            if (loaded < 0)
                return loaded;

            bool copied = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                // The entry may have been evicted between acquire and here;
                // retry rather than copy the wrong block.
                bool evicted = entry->device != &device || entry->block != index ||
                               !entry->valid || entry->busy;

#ifdef ASTIA_BLK_CACHE_TEST
                if (forced_evictions != 0) {
                    --forced_evictions;

                    evicted = true;
                }
#endif

                if (!evicted) {
                    if (write) {
                        copy_bytes(entry->data + in_block, bytes + done, chunk);

                        entry->dirty = true;
                    }
                    else {
                        copy_bytes(bytes + done, entry->data + in_block, chunk);
                    }

                    copied = true;
                }
            }

            if (!copied) {
                // The entry kept being evicted or loaded by another thread:
                // retry a bounded number of times, never spin forever.
                if (++attempts >= max_acquire_attempts)
                    return -EAGAIN;

                arch::cpu::relax();

                continue;
            }

            // Keep partial-block writes write-through: the merged block goes
            // back immediately, so no stale copy outlives the operation that
            // produced it.
            if (write) {
                const long flushed = flush_overlapping(device, position, chunk);
                if (flushed < 0)
                    return flushed;
            }

            done += chunk;
        }

        return static_cast<long>(length);
    }

    long cache::acquire(blkdev& device, u64 index, cached_block*& entry) {
        const u32 block_size = device.block_size();

        while (true) {
            enum class step : u8 { none, load, write_back };

            step          todo   = step::none;
            cached_block* target = nullptr;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                cached_block* found = nullptr;

                for (cached_block& candidate : _blocks) {
                    if (candidate.device == &device && candidate.block == index &&
                        (candidate.valid || candidate.busy)) {
                        found = &candidate;

                        break;
                    }
                }

                if (found != nullptr && !found->busy) {
                    found->stamp = ++_clock;

                    entry = found;

                    return 0;
                }

                if (found == nullptr) {
                    cached_block* victim = nullptr;

                    for (cached_block& candidate : _blocks) {
                        if (candidate.busy)
                            continue;

                        if (victim == nullptr || candidate.stamp < victim->stamp)
                            victim = &candidate;
                    }

                    if (victim != nullptr) {
                        victim->busy = true;
                        target       = victim;

                        if (victim->valid && victim->dirty) {
                            todo = step::write_back;
                        }
                        else {
                            // Claim the key before the load: a concurrent
                            // lookup must find this busy entry instead of
                            // loading a second copy of the same block.
                            victim->valid  = false;
                            victim->dirty  = false;
                            victim->device = &device;
                            victim->block  = index;
                            todo           = step::load;
                        }
                    }
                }
            }

            if (todo == step::write_back) {
                const long result = write_back(*target);
                if (result < 0)
                    return result;

                continue;
            }

            if (todo == step::load) {
                if (target->data == nullptr || target->block_size != block_size) {
                    delete[] target->data;

                    target->data       = new (std::nothrow) u8[block_size];
                    target->block_size = block_size;
                }

                if (target->data == nullptr) {
                    arch::interrupt_spinlock_guard guard(_lock);

                    target->busy = false;

                    return -ENOMEM;
                }

                const long result =
                    device.read_blocks(target->data, block_size, index * block_size);

                arch::interrupt_spinlock_guard guard(_lock);

                target->busy = false;

                if (result < 0) {
                    target->device = nullptr;
                    target->block  = no_block;

                    return result;
                }

                target->device = &device;
                target->block  = index;
                target->valid  = true;
                target->dirty  = false;
                target->stamp  = ++_clock;

                entry = target;

                return 0;
            }

            arch::cpu::relax();
        }
    }

    long cache::write_back(cached_block& entry) {
        blkdev* device = entry.device;

        const u64 block      = entry.block;
        const u32 block_size = entry.block_size;

        const long result =
            device->write_blocks(entry.data, block_size, block * block_size);

        arch::interrupt_spinlock_guard guard(_lock);

        entry.busy = false;

        // A failed write-back keeps the block dirty: it is still the only
        // copy of the data and the next flush must retry it.
        if (result < 0)
            return result;

        drop(entry);

        return 0;
    }

    void cache::drop(cached_block& entry) {
        entry.device = nullptr;
        entry.block  = no_block;
        entry.valid  = false;
        entry.dirty  = false;
    }

    long cache::flush(blkdev& device) {
        while (true) {
            cached_block* target = nullptr;

            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                for (cached_block& entry : _blocks) {
                    if (entry.device != &device || !entry.valid || !entry.dirty)
                        continue;

                    if (entry.busy) {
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
                arch::cpu::relax();

                continue;
            }

            const long result = write_back(*target);
            if (result < 0)
                return result;
        }
    }

    long cache::flush_overlapping(blkdev& device, u64 offset, u32 length) {
        if (length == 0)
            return 0;

        const u32 block_size = device.block_size();
        if (block_size == 0)
            return -EINVAL;

        const u64 first = offset / block_size;
        const u64 last  = (offset + length - 1) / block_size;

        while (true) {
            cached_block* target = nullptr;

            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                for (cached_block& entry : _blocks) {
                    if (entry.device != &device || !(entry.valid || entry.busy) ||
                        entry.block < first || entry.block > last)
                        continue;

                    if (entry.busy) {
                        wait = true;

                        continue;
                    }

                    if (entry.dirty) {
                        entry.busy = true;
                        target     = &entry;

                        break;
                    }

                    drop(entry);
                }

                if (target == nullptr && !wait)
                    return 0;
            }

            if (target == nullptr) {
                arch::cpu::relax();

                continue;
            }

            const long result = write_back(*target);
            if (result < 0)
                return result;
        }
    }

    void cache::release(blkdev& device) {
        (void) flush(device);

        while (true) {
            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                for (cached_block& entry : _blocks) {
                    if (entry.device != &device)
                        continue;

                    if (entry.busy) {
                        wait = true;

                        continue;
                    }

                    drop(entry);
                }

                if (!wait)
                    return;
            }

            arch::cpu::relax();
        }
    }

    void cache::configure(blkdev& device) {
        (void) flush(device);

        arch::interrupt_spinlock_guard guard(_lock);

        for (cached_block& entry : _blocks) {
            if (entry.device == &device && !entry.busy)
                drop(entry);
        }
    }

    core::task<long> cache::read_async(blkdev& device, void* buffer, u32 length,
                                       u64 offset, fs::file& io, u64 base,
                                       core::cltoken token) {
        const u32 block_size = device.block_size();

        if (block_size == 0 || offset > device.size_bytes() ||
            length > device.size_bytes() - offset)
            co_return -EINVAL;

        if (length == 0)
            co_return 0;

        if ((offset % block_size) == 0 && (length % block_size) == 0) {
            auto flushed =
                co_await flush_overlapping_async(device, offset, length, io, base, token);
            if (!flushed)
                co_return static_cast<long>(error_errno(flushed.error));

            if (flushed.value < 0)
                co_return flushed.value;

            auto result =
                co_await submit_block_read(io, base, buffer, length, offset, token);
            if (!result)
                co_return static_cast<long>(error_errno(result.error));

            co_return static_cast<long>(result.value);
        }

        auto result = co_await transfer_async(device, buffer, length, offset, false, io,
                                              base, token);
        if (!result)
            co_return static_cast<long>(error_errno(result.error));

        co_return result.value;
    }

    core::task<long> cache::write_async(blkdev& device, const void* buffer, u32 length,
                                        u64 offset, fs::file& io, u64 base,
                                        core::cltoken token) {
        const u32 block_size = device.block_size();

        if (block_size == 0 || offset > device.size_bytes() ||
            length > device.size_bytes() - offset)
            co_return -EINVAL;

        if (length == 0)
            co_return 0;

        if ((offset % block_size) == 0 && (length % block_size) == 0) {
            auto flushed =
                co_await flush_overlapping_async(device, offset, length, io, base, token);
            if (!flushed)
                co_return static_cast<long>(error_errno(flushed.error));

            if (flushed.value < 0)
                co_return flushed.value;

            auto result =
                co_await submit_block_write(io, base, buffer, length, offset, token);
            if (!result)
                co_return static_cast<long>(error_errno(result.error));

            co_return static_cast<long>(result.value);
        }

        auto result = co_await transfer_async(device, const_cast<void*>(buffer), length,
                                              offset, true, io, base, token);
        if (!result)
            co_return static_cast<long>(error_errno(result.error));

        co_return result.value;
    }

    core::task<long> cache::transfer_async(blkdev& device, void* buffer, u32 length,
                                           u64 offset, bool write, fs::file& io, u64 base,
                                           core::cltoken token) {
        auto* bytes = static_cast<u8*>(buffer);

        const u32 block_size = device.block_size();

        u32 done = 0;

        // Accumulated across the whole transfer (see transfer()).
        u32 attempts = 0;

        while (done < length) {
            if (token.canceled())
                co_return -ECANCELED;

            const u64 position = offset + done;
            const u64 index    = position / block_size;
            const u32 in_block = static_cast<u32>(position % block_size);
            const u32 left     = length - done;
            const u32 room     = block_size - in_block;
            const u32 chunk    = left < room ? left : room;

            if (write && in_block == 0 && chunk == block_size) {
                auto flushed = co_await flush_overlapping_async(device, position, chunk,
                                                                io, base, token);
                if (!flushed)
                    co_return static_cast<long>(error_errno(flushed.error));

                if (flushed.value < 0)
                    co_return flushed.value;

                auto written = co_await submit_block_write(io, base, bytes + done, chunk,
                                                           position, token);
                if (!written)
                    co_return static_cast<long>(error_errno(written.error));

                done += chunk;

                continue;
            }

            cached_block* entry = nullptr;

            auto loaded = co_await acquire_async(device, index, entry, io, base, token);

            if (!loaded)
                co_return static_cast<long>(error_errno(loaded.error));

            if (loaded.value < 0)
                co_return loaded.value;

            bool copied = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                bool evicted = entry->device != &device || entry->block != index ||
                               !entry->valid || entry->busy;

#ifdef ASTIA_BLK_CACHE_TEST
                if (forced_evictions != 0) {
                    --forced_evictions;

                    evicted = true;
                }
#endif

                if (!evicted) {
                    if (write) {
                        copy_bytes(entry->data + in_block, bytes + done, chunk);

                        entry->dirty = true;
                    }
                    else {
                        copy_bytes(bytes + done, entry->data + in_block, chunk);
                    }

                    copied = true;
                }
            }

            if (!copied) {
                // The entry kept being evicted or loaded by another thread:
                // retry a bounded number of times, never spin forever.
                if (++attempts >= max_acquire_attempts)
                    co_return -EAGAIN;

                arch::cpu::relax();

                continue;
            }

            if (write) {
                auto flushed = co_await flush_overlapping_async(device, position, chunk,
                                                                io, base, token);
                if (!flushed)
                    co_return static_cast<long>(error_errno(flushed.error));

                if (flushed.value < 0)
                    co_return flushed.value;
            }

            done += chunk;
        }

        co_return static_cast<long>(length);
    }

    core::task<long> cache::acquire_async(blkdev& device, u64 index, cached_block*& entry,
                                          fs::file& io, u64 base, core::cltoken token) {
        const u32 block_size = device.block_size();

        while (true) {
            if (token.canceled())
                co_return -ECANCELED;

            enum class step : u8 { none, load, write_back, wait };

            step          todo   = step::none;
            cached_block* target = nullptr;

            u64 generation = 0;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                generation = _waiters.generation();

                cached_block* found = nullptr;

                for (cached_block& candidate : _blocks) {
                    if (candidate.device == &device && candidate.block == index &&
                        (candidate.valid || candidate.busy)) {
                        found = &candidate;

                        break;
                    }
                }

                if (found != nullptr && !found->busy) {
                    found->stamp = ++_clock;

                    entry = found;

                    co_return 0;
                }

                if (found != nullptr) {
                    todo = step::wait;
                }
                else {
                    cached_block* victim = nullptr;

                    for (cached_block& candidate : _blocks) {
                        if (candidate.busy)
                            continue;

                        if (victim == nullptr || candidate.stamp < victim->stamp)
                            victim = &candidate;
                    }

                    if (victim == nullptr) {
                        todo = step::wait;
                    }
                    else {
                        victim->busy = true;
                        target       = victim;

                        if (victim->valid && victim->dirty) {
                            todo = step::write_back;
                        }
                        else {
                            // Claim the key before the load: a concurrent
                            // lookup must find this busy entry instead of
                            // loading a second copy of the same block.
                            victim->valid  = false;
                            victim->dirty  = false;
                            victim->device = &device;
                            victim->block  = index;
                            todo           = step::load;
                        }
                    }
                }
            }

            if (todo == step::wait) {
                auto result = co_await _waiters.wait(0, generation, token);
                if (!result)
                    co_return -ECANCELED;

                continue;
            }

            if (todo == step::write_back) {
                auto result = co_await write_back_async(*target, io, base, token);
                if (!result)
                    co_return static_cast<long>(error_errno(result.error));

                if (result.value < 0)
                    co_return result.value;

                continue;
            }

            if (todo == step::load) {
                if (target->data == nullptr || target->block_size != block_size) {
                    delete[] target->data;

                    target->data       = new (std::nothrow) u8[block_size];
                    target->block_size = block_size;
                }

                if (target->data == nullptr) {
                    {
                        arch::interrupt_spinlock_guard guard(_lock);

                        target->busy = false;
                    }

                    _waiters.wake();

                    co_return -ENOMEM;
                }

                auto result = co_await submit_block_read(
                    io, base, target->data, block_size, index * block_size, token);

                long load_result = 0;

                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    target->busy = false;

                    if (!result) {
                        target->device = nullptr;
                        target->block  = no_block;

                        load_result = static_cast<long>(error_errno(result.error));
                    }
                    else {
                        target->device = &device;
                        target->block  = index;
                        target->valid  = true;
                        target->dirty  = false;
                        target->stamp  = ++_clock;

                        entry = target;
                    }
                }

                _waiters.wake();

                co_return load_result;
            }
        }
    }

    core::task<long> cache::write_back_async(cached_block& entry, fs::file& io, u64 base,
                                             core::cltoken token) {
        const u64 block      = entry.block;
        const u32 block_size = entry.block_size;

        auto result = co_await submit_block_write(io, base, entry.data, block_size,
                                                  block * block_size, token);

        long write_result = 0;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            entry.busy = false;

            // A failed write-back keeps the block dirty: it is still the only
            // copy of the data and the next flush must retry it.
            if (!result)
                write_result = static_cast<long>(error_errno(result.error));
            else
                drop(entry);
        }

        _waiters.wake();

        co_return write_result;
    }

    core::task<long> cache::flush_overlapping_async(blkdev& device, u64 offset,
                                                    u32 length, fs::file& io, u64 base,
                                                    core::cltoken token) {
        if (length == 0)
            co_return 0;

        const u32 block_size = device.block_size();
        if (block_size == 0)
            co_return -EINVAL;

        const u64 first = offset / block_size;
        const u64 last  = (offset + length - 1) / block_size;

        while (true) {
            if (token.canceled())
                co_return -ECANCELED;

            cached_block* target = nullptr;

            u64  generation = 0;
            bool any_busy   = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                generation = _waiters.generation();

                for (cached_block& entry : _blocks) {
                    if (entry.device != &device || !(entry.valid || entry.busy) ||
                        entry.block < first || entry.block > last)
                        continue;

                    if (entry.busy) {
                        any_busy = true;

                        continue;
                    }

                    if (entry.dirty) {
                        entry.busy = true;
                        target     = &entry;

                        break;
                    }

                    drop(entry);
                }

                if (target == nullptr && !any_busy)
                    co_return 0;
            }

            if (target == nullptr) {
                auto result = co_await _waiters.wait(0, generation, token);
                if (!result)
                    co_return -ECANCELED;

                continue;
            }

            auto result = co_await write_back_async(*target, io, base, token);
            if (!result)
                co_return static_cast<long>(error_errno(result.error));

            if (result.value < 0)
                co_return result.value;
        }
    }

    cache::adapter cache::for_device(device_file& file, u64 file_offset) {
        const physical_location where = file.locate(file_offset);

        if (where.device == nullptr)
            return adapter(*this, nullptr, file, 0, 0);

        return adapter(*this, where.device, file, where.offset - file_offset,
                       where.offset);
    }

    core::task<long> cache::adapter::read(void* buffer, u32 length, core::cltoken token) {
        if (_device == nullptr)
            co_return -EINVAL;

        auto result = co_await _owner.read_async(*_device, buffer, length, _device_offset,
                                                 _target, _base, token);
        if (!result)
            co_return static_cast<long>(error_errno(result.error));

        co_return result.value;
    }

    core::task<long> cache::adapter::write(const void* buffer, u32 length,
                                           core::cltoken token) {
        if (_device == nullptr)
            co_return -EINVAL;

        auto result = co_await _owner.write_async(*_device, buffer, length,
                                                  _device_offset, _target, _base, token);
        if (!result)
            co_return static_cast<long>(error_errno(result.error));

        co_return result.value;
    }
} // namespace astia::dev::blk
