#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/fs.hpp>
#include <astia/io.hpp>

namespace astia::fs {
    /// Which endpoints a descriptor binds, from its private open flags.
    constexpr bool pipe_read_endpoint(u32 flags) {
        return (flags & pipe_read_endpoint_flag) != 0;
    }

    constexpr bool pipe_write_endpoint(u32 flags) {
        return (flags & pipe_write_endpoint_flag) != 0;
    }

    /// Byte ring behind a pipe or a named FIFO.  Anonymous pipes and FIFO
    /// endpoints open the same object, so both share one set of read/write,
    /// park, wake and poll semantics.  Endpoint accounting is separate from
    /// the descriptor: dup/fork share the ring while their descriptor
    /// numbers need not match, so readiness is always signalled by backing
    /// object through the owner the buffer is attached to.
    class pipe_buffer {
        public:
        static constexpr u32 capacity_bytes = 4096;

        /// The file object that services this buffer's parked requests.
        /// Readiness is delivered to that owner, never to a descriptor.
        void attach(const file* owner) {
            _owner = owner;
        }

        /// Copy up to `length` bytes, or 0 when the ring is empty.
        long read(void* buffer, u32 length);
        /// Copy into the ring.  An all-or-none write parks unless the whole
        /// range fits, so two writers can never interleave partial records
        /// inside one atomic write.
        long write(const void* buffer, u32 length, bool all_or_none);
        /// Readiness for one or both endpoint kinds.
        u32 poll(u32 events, bool read_endpoint, bool write_endpoint);
        /// Publish an open endpoint, or one more reference to it.
        void open_endpoint(bool read, bool write);
        /// Withdraw an endpoint and wake whoever waited on it.
        void close_endpoint(bool read, bool write);
        /// Coroutine forms: copy, or wait for data/space.  A read returns 0
        /// at end of file (no writers), a write fails with EPIPE when the
        /// last reader is gone.  `all_or_none` keeps a record-sized write
        /// atomic: it waits until the whole range fits.
        core::task<i64> read_async(void* buffer, u32 length, core::cltoken token,
                                   bool nonblock);
        core::task<i64> write_async(const void* buffer, u32 length, bool all_or_none,
                                    core::cltoken token, bool nonblock);
        /// Vector forms: one buffer at a time, stopping short like readv(2).
        core::task<i64> read_vector(span<const buffer> buffers, core::cltoken token,
                                    bool nonblock);
        core::task<i64> write_vector(span<const buffer> buffers, core::cltoken token,
                                     bool nonblock);

        private:
        void signal();

        u32              _head = 0;
        u32              _tail = 0;
        core::spinlock   _lock;
        u8               _data[capacity_bytes]{};
        u32              _readers = 0;
        u32              _writers = 0;
        const file*      _owner   = nullptr;
        core::wait_queue _waiters;
    };
} // namespace astia::fs
