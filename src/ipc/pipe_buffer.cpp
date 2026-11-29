#include "pipe_buffer.hpp"

#include <astia/api/errno.h>
#include <astia/atomic.hpp>

#include "../sys/aio.hpp"

namespace astia::fs {
    void pipe_buffer::signal() {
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

    long pipe_buffer::submit(io::request& request) {
        const bool all_or_none = request.direction() == io::direction::output &&
                                 !request.nonblock() &&
                                 request.length() <= capacity_bytes;
        const long result = request.direction() == io::direction::input
                                ? read(request.buffer(), request.length())
                                : write(request.buffer(), request.length(), all_or_none);

        if (result == 0 && request.length() == 0)
            request.complete(true);
        else if (result == 0 && request.direction() == io::direction::input &&
                 astia::atomic_ref<u32>(_writers).load(astia::memory_order::acquire) == 0)
            request.complete(true);
        else if (result == 0 && request.nonblock())
            return -EAGAIN;
        else if (result == 0)
            request.stage(1);

        return result;
    }
} // namespace astia::fs
