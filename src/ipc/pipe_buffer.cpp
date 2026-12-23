#include "pipe_buffer.hpp"

#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/mapping.hpp>

#include "../sys/aio.hpp"

namespace astia::fs {
    void pipe_buffer::signal() {
        // Coroutine waiters re-check the ring; the owner is the poll/readiness
        // path for the AIO ring.
        _waiters.wake();

        if (_owner != nullptr)
            sys::io_device_ready_context(_owner);
    }

    long pipe_buffer::read(void* buffer, u32 length) {
        if (buffer == nullptr && length != 0)
            return -EFAULT;

        u32 count = 0;

        {
            core::spinlock_guard guard(_lock);

            const u32 tail      = _tail;
            const u32 head      = _head;
            const u32 available = head - tail;
            if (available == 0)
                return 0;

            count = available < length ? available : length;

            auto* out = static_cast<u8*>(buffer);

            for (u32 i = 0; i < count; ++i) {
                out[i] = _data[(tail + i) & (capacity_bytes - 1)];
            }

            _tail = tail + count;
        }

        // A reader creates space for a parked writer.
        signal();

        return count;
    }

    long pipe_buffer::write(const void* buffer, u32 length, bool all_or_none) {
        if (buffer == nullptr && length != 0)
            return -EFAULT;

        if (astia::atomic_ref<u32>(_readers).load(astia::memory_order::acquire) == 0)
            return -EPIPE;

        u32 count = 0;

        {
            core::spinlock_guard guard(_lock);

            const u32 head = _head;
            const u32 tail = _tail;
            const u32 free = capacity_bytes - (head - tail);

            if (free == 0 || (all_or_none && free < length))
                return 0;

            count = free < length ? free : length;

            const auto* in = static_cast<const u8*>(buffer);

            for (u32 i = 0; i < count; ++i) {
                _data[(head + i) & (capacity_bytes - 1)] = in[i];
            }

            _head = head + count;
        }

        // A writer makes data available to parked readers.  The engine
        // retries the operation after the release above, so its acquire load
        // observes the published bytes.
        signal();

        return count;
    }

    u32 pipe_buffer::poll(u32 events, bool read_endpoint, bool write_endpoint) {
        core::spinlock_guard guard(_lock);

        u32 result = 0;

        if (read_endpoint) {
            if (_head != _tail)
                result |= POLLIN;

            if (astia::atomic_ref<u32>(_writers).load(astia::memory_order::acquire) == 0)
                result |= POLLIN | POLLHUP;
        }

        if (write_endpoint) {
            if (astia::atomic_ref<u32>(_readers).load(astia::memory_order::acquire) == 0)
                result |= POLLERR;
            else if (capacity_bytes - (_head - _tail) != 0)
                result |= POLLOUT;
        }

        return result & (events | POLLERR | POLLHUP);
    }

    void pipe_buffer::open_endpoint(bool read, bool write) {
        if (read)
            astia::atomic_ref<u32>(_readers).fetch_add(1u, astia::memory_order::acq_rel);

        if (write)
            astia::atomic_ref<u32>(_writers).fetch_add(1u, astia::memory_order::acq_rel);
    }

    void pipe_buffer::close_endpoint(bool read, bool write) {
        bool released = false;

        if (read && astia::atomic_ref<u32>(_readers).fetch_sub(
                        1u, astia::memory_order::acq_rel) == 1)
            released = true;

        if (write && astia::atomic_ref<u32>(_writers).fetch_sub(
                         1u, astia::memory_order::acq_rel) == 1)
            released = true;

        if (released)
            signal();
    }

    core::task<i64> pipe_buffer::read_async(void* buffer, u32 length, core::cltoken token,
                                            bool nonblock) {
        while (true) {
            if (token.canceled())
                co_return error_t::ecanceled;

            const u64 generation = _waiters.generation();

            const long moved = read(buffer, length);

            if (moved != 0)
                co_return static_cast<i64>(moved);

            // End of file: the last writer withdrew.
            if (astia::atomic_ref<u32>(_writers).load(astia::memory_order::acquire) == 0)
                co_return i64{0};

            if (nonblock)
                co_return error_t::eagain;

            // wait() returns 0 when a wake was missed between the condition
            // check and arm(): re-check the ring and the writer count instead
            // of mistaking that for a cancellation.
            const auto woke = co_await _waiters.wait(POLLIN, generation, token);

            if (!woke && token.canceled())
                co_return error_t::ecanceled;
        }
    }

    core::task<i64> pipe_buffer::write_async(const void* buffer, u32 length,
                                             bool all_or_none, core::cltoken token,
                                             bool nonblock) {
        while (true) {
            if (token.canceled())
                co_return error_t::ecanceled;

            const u64 generation = _waiters.generation();

            const long moved = write(buffer, length, all_or_none);

            if (moved > 0)
                co_return static_cast<i64>(moved);

            if (moved < 0)
                co_return error_from_errno(static_cast<i32>(-moved));

            if (nonblock)
                co_return error_t::eagain;

            // As in read_async: a missed wake (0) is not a cancellation.
            const auto woke = co_await _waiters.wait(POLLOUT, generation, token);

            if (!woke && token.canceled())
                co_return error_t::ecanceled;
        }
    }

    core::task<i64> pipe_buffer::read_vector(span<const buffer> buffers,
                                             core::cltoken token, bool nonblock) {
        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            auto result = co_await read_async(entry.data, static_cast<u32>(entry.length),
                                              token, nonblock);
            if (!result) {
                if (total != 0)
                    co_return total;

                co_return result.error;
            }

            total += result.value;

            if (static_cast<usz>(result.value) < entry.length)
                break;
        }

        co_return total;
    }

    core::task<i64> pipe_buffer::write_vector(span<const buffer> buffers,
                                              core::cltoken token, bool nonblock) {
        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            // A blocking record that fits waits for the whole range, so two
            // writers can never interleave inside one write.
            const bool all_or_none = !nonblock && entry.length <= capacity_bytes;

            auto result = co_await write_async(entry.data, static_cast<u32>(entry.length),
                                               all_or_none, token, nonblock);

            if (!result) {
                if (total != 0)
                    co_return total;

                co_return result.error;
            }

            total += result.value;

            if (static_cast<usz>(result.value) < entry.length)
                break;
        }

        co_return total;
    }
} // namespace astia::fs
