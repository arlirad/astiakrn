#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/mapping.hpp>
#include <astia/mm/phys_window.hpp>

#include "tmpfs.hpp"

namespace astia::fs::filesystems {
    namespace {
        alignas(8) u64 next_inode = 2;
    } // namespace

    tmpfs_file::tmpfs_file(usz pages, file_mode mode)
        : _storage(mode.is_directory() ? nullptr : mm::phys_region::create_lazy(pages)),
          _mode(mode), _inode(astia::atomic_ref<u64>(next_inode)
                                  .fetch_add(1u, astia::memory_order::relaxed)) {}

    tmpfs_file::~tmpfs_file() {
        if (_storage != nullptr)
            _storage->release();
    }

    // A tmpfs file is memory: nothing can park, so the vector operations
    // copy straight into the page store instead of building an io::request
    // per buffer just to reach read_ready()/write_ready().
    core::task<i64> tmpfs_file::readv(span<const buffer> buffers, u64 offset,
                                      core::cltoken token, bool nonblock) {
        (void) nonblock;

        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            const long moved = read_ready(entry.data, static_cast<u32>(entry.length),
                                          offset + static_cast<u64>(total));
            if (moved < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        co_return total;
    }

    core::task<i64> tmpfs_file::writev(span<const buffer> buffers, u64 offset,
                                       core::cltoken token, bool nonblock) {
        (void) nonblock;

        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            const long moved = write_ready(entry.data, static_cast<u32>(entry.length),
                                           offset + static_cast<u64>(total));
            if (moved < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        co_return total;
    }

    long tmpfs_file::read_ready(void* buffer, u32 length, u64 offset) {
        core::spinlock_guard guard(_lock);

        if (buffer == nullptr && length != 0)
            return -EFAULT;

        if (_storage == nullptr)
            return -EIO;

        if (offset >= _size)
            return 0;

        const u64 count = (_size - offset) < length ? _size - offset : length;

        auto* target = static_cast<u8*>(buffer);

        const u64 page_bytes = mm::phys_region::frame_size;

        u64 done = 0;

        mm::phys_window source_window;

        while (done < count) {
            const u64 position = offset + done;
            const u64 page     = position / page_bytes;
            const u64 within   = position % page_bytes;
            const u64 chunk    = (count - done) < (page_bytes - within)
                                     ? (count - done)
                                     : (page_bytes - within);

            // A lazy page that was never written reads as zero.
            const auto* source = _storage->map_page(source_window, static_cast<usz>(page))
                                     ? static_cast<const u8*>(source_window.address())
                                     : nullptr;

            if (source == nullptr) {
                for (u64 i = 0; i < chunk; ++i) {
                    target[done + i] = 0;
                }
            }
            else {
                for (u64 i = 0; i < chunk; ++i) {
                    target[done + i] = source[within + i];
                }
            }

            done += chunk;
        }

        if (count != 0)
            advance_times(true, false, false);

        return static_cast<long>(count);
    }

    long tmpfs_file::write_ready(const void* buffer, u32 length, u64 offset) {
        core::spinlock_guard guard(_lock);

        if (buffer == nullptr && length != 0)
            return -EFAULT;

        if (_storage == nullptr)
            return -EIO;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 capacity   = tmpfs_max_pages * page_bytes;

        if (offset >= capacity || static_cast<u64>(length) > capacity - offset)
            return -ENOSPC;

        const u64 end    = offset + length;
        const usz needed = static_cast<usz>((end + page_bytes - 1) / page_bytes);

        const long grown = grow_locked(needed);
        if (grown != 0)
            return grown;

        const auto*     source = static_cast<const u8*>(buffer);
        mm::phys_window target_window;

        // A seek past the end leaves a hole; materialise and zero it so a
        // later read cannot observe stale frames.
        for (u64 position = _size; position < offset;) {
            const u64 page   = position / page_bytes;
            const u64 within = position % page_bytes;
            const u64 chunk  = (offset - position) < (page_bytes - within)
                                   ? (offset - position)
                                   : (page_bytes - within);

            if (!_storage->ensure_page(static_cast<usz>(page), true))
                return -ENOMEM;

            if (!_storage->map_page(target_window, static_cast<usz>(page)))
                return -EIO;

            auto* target = static_cast<u8*>(target_window.address());

            for (u64 i = 0; i < chunk; ++i) {
                target[within + i] = 0;
            }

            position += chunk;
        }

        u64 done = 0;

        while (done < length) {
            const u64 position = offset + done;
            const u64 page     = position / page_bytes;
            const u64 within   = position % page_bytes;
            const u64 chunk    = (length - done) < (page_bytes - within)
                                     ? (length - done)
                                     : (page_bytes - within);

            if (!_storage->ensure_page(static_cast<usz>(page), true))
                return -ENOMEM;

            if (!_storage->map_page(target_window, static_cast<usz>(page)))
                return -EIO;

            auto* target = static_cast<u8*>(target_window.address());

            for (u64 i = 0; i < chunk; ++i) {
                target[within + i] = source[done + i];
            }

            done += chunk;
        }

        if (offset + length > _size)
            _size = offset + length;

        advance_times(false, true, true);

        return static_cast<long>(length);
    }

    core::task<i64> tmpfs_file::sync(core::cltoken) {
        core::spinlock_guard guard(_lock);

        if (_storage == nullptr || !_mode.is_regular())
            co_return -EINVAL;

        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        co_return 0;
    }

    core::task<i64> tmpfs_file::sync_mapping(mm::phys_region* mapping, u64 offset,
                                             u64 length, u32, core::cltoken) {
        const u64 page_bytes = mm::phys_region::frame_size;

        if (length == 0 || (offset % page_bytes) != 0 || (length % page_bytes) != 0 ||
            offset > ~u64{0} - length || mapping != _storage || _storage == nullptr ||
            offset >= tmpfs_max_pages * page_bytes)
            co_return -EINVAL;

        if (length > tmpfs_max_pages * page_bytes - offset)
            co_return -EINVAL;

        core::spinlock_guard guard(_lock);

        const u64 range_end = offset + length;

        mm::phys_window source_window;
        mm::phys_window target_window;

        for (u64 page_offset = 0; page_offset < length; page_offset += page_bytes) {
            const u64 current       = offset + page_offset;
            const u64 page_end      = current + page_bytes;
            const u64 visible_start = current < _size ? current : _size;
            const u64 visible_end   = page_end < _size ? page_end : _size;

            if (!_storage->ensure_page(static_cast<usz>(current / page_bytes), true))
                co_return -ENOMEM;

            const usz page = static_cast<usz>(current / page_bytes);

            if (!mapping->map_page(source_window, page) ||
                !_storage->map_page(target_window, page))
                co_return -EIO;

            const auto* source = static_cast<const u8*>(source_window.address());
            auto*       target = static_cast<u8*>(target_window.address());

            if (visible_start < visible_end) {
                const u64 first = visible_start - current;
                const u64 count = visible_end - visible_start;

                for (u64 i = 0; i < count; ++i) {
                    target[first + i] = source[first + i];
                }
            }

            const u64 zero_start = visible_end > current ? visible_end : current;
            const u64 zero_end   = page_end < range_end ? page_end : range_end;

            for (u64 i = zero_start; i < zero_end; ++i) {
                target[i - current] = 0;
            }
        }

        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        advance_times(false, true, true);

        co_return 0;
    }

    core::task<i64> tmpfs_file::truncate(u64 length, core::cltoken) {
        co_return truncate_ready(length);
    }

    long tmpfs_file::truncate_ready(u64 length) {
        core::spinlock_guard guard(_lock);

        if (_storage == nullptr)
            return -EIO;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 capacity   = tmpfs_max_pages * page_bytes;

        if (length > capacity)
            return -ENOSPC;

        const usz needed = static_cast<usz>((length + page_bytes - 1) / page_bytes);

        const long grown = grow_locked(needed);
        if (grown != 0)
            return grown;

        // Zero the bytes the size change exposes or hides.  Unmaterialised
        // pages already read as zero, so only materialised frames need work.
        const u64 begin = length < _size ? length : _size;
        const u64 end   = length < _size ? _size : length;

        mm::phys_window target_window;

        for (u64 position = begin; position < end;) {
            const u64 page   = position / page_bytes;
            const u64 within = position % page_bytes;
            const u64 chunk  = (end - position) < (page_bytes - within)
                                   ? (end - position)
                                   : (page_bytes - within);

            if (_storage->map_page(target_window, static_cast<usz>(page))) {
                auto* target = static_cast<u8*>(target_window.address());

                for (u64 i = 0; i < chunk; ++i) {
                    target[within + i] = 0;
                }
            }

            position += chunk;
        }

        _size = length;

        advance_times(false, true, true);

        return 0;
    }

    core::task<i64> tmpfs_file::fallocate(u64 offset, u64 length, u32 mode,
                                          core::cltoken) {
        if (mode != 0)
            co_return -EOPNOTSUPP;

        co_return fallocate_ready(offset, length);
    }

    long tmpfs_file::fallocate_ready(u64 offset, u64 length) {
        core::spinlock_guard guard(_lock);

        if (_storage == nullptr)
            return -EIO;

        if (length == 0)
            return 0;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 capacity   = tmpfs_max_pages * page_bytes;

        if (offset >= capacity || length > capacity - offset)
            return -ENOSPC;

        const u64 end    = offset + length;
        const usz needed = static_cast<usz>((end + page_bytes - 1) / page_bytes);

        const long grown = grow_locked(needed);
        if (grown != 0)
            return grown;

        // Materialise the backing frames without touching _size: the space
        // is reserved, the file still ends where it did.
        const usz first = static_cast<usz>(offset / page_bytes);
        const usz last  = static_cast<usz>((end - 1) / page_bytes);

        for (usz page = first; page <= last; ++page) {
            if (!_storage->ensure_page(page, true))
                return -ENOMEM;
        }

        return 0;
    }

    long tmpfs_file::grow_locked(usz needed) {
        if (_storage == nullptr)
            return -EIO;

        if (needed <= _storage->pages())
            return 0;

        if (needed > tmpfs_max_pages)
            return -ENOSPC;

        // Moving the lazy region would leave every existing mapping pointing
        // at the old frames.  A mapped file keeps the fixed ceiling instead.
        if (_storage->references() != 1)
            return -ENOSPC;

        usz capacity = _storage->pages();

        while (capacity < needed) {
            const usz next =
                capacity > tmpfs_max_pages / 2 ? tmpfs_max_pages : capacity * 2;
            if (next <= capacity)
                return -ENOSPC;

            capacity = next;
        }

        auto* grown = mm::phys_region::create_lazy(capacity);
        if (grown == nullptr)
            return -ENOMEM;

        const usz page_bytes = mm::phys_region::frame_size;

        mm::phys_window source_window;
        mm::phys_window target_window;

        for (usz page = 0; page < _storage->pages(); ++page) {
            if (!_storage->map_page(source_window, page))
                continue;

            const auto* source = static_cast<const u8*>(source_window.address());

            if (!grown->ensure_page(page, false)) {
                grown->release();

                return -ENOMEM;
            }

            if (!grown->map_page(target_window, page)) {
                grown->release();

                return -EIO;
            }

            auto* target = static_cast<u8*>(target_window.address());

            for (usz i = 0; i < page_bytes; ++i) {
                target[i] = source[i];
            }
        }

        _storage->release();

        _storage = grown;

        return 0;
    }

    long tmpfs_file::touch(const file_timestamps& times) {
        core::spinlock_guard guard(_lock);

        _times.atime_sec  = times.atime_sec;
        _times.atime_nsec = times.atime_nsec;
        _times.mtime_sec  = times.mtime_sec;
        _times.mtime_nsec = times.mtime_nsec;

        u64 ctime_sec  = times.mtime_sec;
        u64 ctime_nsec = times.mtime_nsec;

        (void) fs::realtime_now(ctime_sec, ctime_nsec);

        _times.ctime_sec  = ctime_sec;
        _times.ctime_nsec = ctime_nsec;

        return 0;
    }

    void tmpfs_file::advance_times(bool atime, bool mtime, bool ctime) {
        u64 sec  = 0;
        u64 nsec = 0;

        if (!fs::realtime_now(sec, nsec))
            return;

        if (atime) {
            _times.atime_sec  = sec;
            _times.atime_nsec = nsec;
        }

        if (mtime) {
            _times.mtime_sec  = sec;
            _times.mtime_nsec = nsec;
        }

        if (ctime) {
            _times.ctime_sec  = sec;
            _times.ctime_nsec = nsec;
        }
    }

    long tmpfs_file::size() const {
        core::spinlock_guard guard(_lock);

        return static_cast<long>(_size);
    }
} // namespace astia::fs::filesystems
