#pragma once

#include <astia/api/errno.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/io.hpp>
#include <astia/io/request_queue.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/shweak.hpp>
#include <astia/span.hpp>

#include "contracts.hpp"
#include "types.hpp"

namespace astia::fs {
    class dgram_sock;
    class stream_sock;

    /// The polymorphic object behind a filesystem node.  Device classes
    /// derive from this interface; the kernel passes these objects
    /// directly, while only the userspace ABI layer translates handles
    /// into them.
    ///
    /// The ring speaks `submit()`: one entry point for both directions,
    /// with the response code carrying the park protocol (<astia/io.hpp>).
    /// The base implementation dispatches to the readable/writable
    /// contracts, so a synchronous file object needs nothing; an object
    /// that must wait for hardware overrides submit() and parks.
    class file : public io::io_target {
        public:
        virtual ~file();

        /// Return the file's data contracts, or nullptr when the direction
        /// is not supported.  The pointers stay valid for the file's
        /// lifetime and allow the caller to select a valid operation
        /// instead of discovering the answer through a failing call.
        virtual optional<readable&> as_readable() {
            return {};
        }

        virtual optional<writable&> as_writable() {
            return {};
        }

        virtual optional<pollable&> as_pollable() {
            return {};
        }

        virtual optional<ioctlable&> as_ioctlable() {
            return {};
        }

        virtual optional<mappable&> as_mappable() {
            return {};
        }

        virtual optional<truncatable&> as_truncatable() {
            return {};
        }

        virtual optional<syncable&> as_syncable() {
            return {};
        }

        /// The asynchronous submission seam.  Only endpoints that actually
        /// park requests expose it; the base request plumbing stays here for
        /// the synchronous paths until each class migrates its own state into
        /// an io_target implementation.
        virtual optional<io::io_target&> as_io_target() {
            return {};
        }

        virtual long submit(io::request& request);

        /// Release any bookkeeping this file owns for `request` when its
        /// flight is cancelled.  The engine calls this from every
        /// cancellation path, so a parked entry is reclaimed by the cancel
        /// itself instead of waiting for a later submit() that may never
        /// come.  The base implementation drops the request from the
        /// synchronous pending queue; a file with its own parked table
        /// overrides it and releases that entry too.  A request is still
        /// retained while it is parked (see <astia/io.hpp>), so this may
        /// never be the only reference that keeps its operation alive.
        virtual void cancel(io::request& request);

        /// A device reported readiness.  The file/device services its own
        /// pending queue here (task context); ring-owned operations are
        /// untouched and are handled by the AIO engine.
        virtual void service_ready() {
            _pending.service();
        }

        virtual long      acquire_controlling_terminal(i32 group);
        virtual long      size() const;
        virtual u32       block_size() const;
        virtual u64       inode() const;
        virtual u32       nlink() const;
        virtual file_mode mode() const;
        virtual uid_t     uid() const;
        virtual gid_t     gid() const;
        virtual long      chmod(file_permissions permissions);
        virtual long      chown(uid_t owner, gid_t group);
        /// Recorded timestamps, or an all-zero value when this backend does
        /// not track them.
        virtual file_timestamps timestamps() const;
        virtual u64             mtime_sec() const;
        virtual u64             mtime_nsec() const;
        virtual long            touch(const file_timestamps& times);
        /// Mark the access time for update after the node was read, listed
        /// or mapped.  A backend that keeps no timestamps ignores it.
        virtual long accessed();
        virtual void duplicate(u32 flags);
        virtual void close(u32 flags);

        /// Return a fresh file object for one open of this node, or an empty
        /// pointer to share the registered node object itself.  devfs binds
        /// the returned object as the open_file parent and attaches the node
        /// lease to it, so the instance lives exactly as long as the open
        /// file descriptions that share it.  A per-open backend must keep
        /// the underlying device state alive for the instance's lifetime.
        virtual mm::shptr<file> open_instance(u32 flags) {
            (void) flags;

            return {};
        }

        /// Coroutine metadata mutators (appended after the legacy sync
        /// slots).  A storage backend parks the inode update; the default
        /// keeps memory-backed files on their synchronous implementation.
        virtual core::task<long> chmod_async(file_permissions permissions);
        virtual core::task<long> chown_async(uid_t owner, gid_t group);
        virtual core::task<long> touch_async(const file_timestamps& times);

        /// Socket capabilities.  A concrete socket overrides exactly one of
        /// these, so callers substitute `dgram_sock`/`stream_sock` without
        /// RTTI or knowledge of the concrete implementation.
        virtual optional<dgram_sock&> as_dgram_sock() {
            return {};
        }

        virtual optional<stream_sock&> as_stream_sock() {
            return {};
        }

        virtual const char* device_name() const {
            return nullptr;
        }

        io::request_queue& pending() {
            return _pending;
        }

        /// Bind the owning shared reference that deferred readiness resolves
        /// against.  The stored handle is weak: a deferred record must not
        /// keep a closed device alive.
        void bind_self(const mm::shptr<file>& owner) {
            if (!owner)
                return;

            arch::interrupt_spinlock_guard guard(_self_lock);

            _self = owner.weak();
        }

        /// Resolve the weak self handle into a retained reference, or an
        /// empty pointer when the owning reference is already gone.  The
        /// handle is bound by open_file(); a file object constructed
        /// directly (tests, early boot) has no self reference until
        /// bind_self() is called, so capability users must tolerate an
        /// empty result instead of assuming event delivery.
        mm::shptr<file> self_reference() const {
            arch::interrupt_spinlock_guard guard(_self_lock);

            return _self.lock();
        }

        protected:
        /// Immediate-completion hooks for the submit engine.  They are not
        /// file operation contracts: an asynchronous backend overrides
        /// submit() and never reaches them.
        virtual long read_ready(void* buffer, u32 length, u64 offset) {
            (void) buffer;
            (void) length;
            (void) offset;

            return -ENOSYS;
        }

        virtual long write_ready(const void* buffer, u32 length, u64 offset) {
            (void) buffer;
            (void) length;
            (void) offset;

            return -ENOSYS;
        }

        public:
        virtual u32 max_transfer() const;

        protected:
        /// The generic device-facing vector engine.  A backend that parks
        /// in submit() returns these tasks; the completion resumes them in
        /// task context.  `call_context` is opaque to the engine and reaches
        /// the backend through `io::request::call_context()`.
        core::task<i64> submit_readv(span<const buffer> buffers, u64 offset,
                                     core::cltoken token, bool nonblock,
                                     bool include_empty = false, bool uncached = false);
        core::task<i64> submit_writev(span<const buffer> buffers, u64 offset,
                                      core::cltoken token, bool nonblock,
                                      const void* call_context = nullptr,
                                      bool include_empty = false, bool uncached = false);

        private:
        io::request_queue      _pending{*this};
        mm::shweak<file>       _self;
        mutable core::spinlock _self_lock;
    };

    /// Scatter submit engine: every entry carries its own offset.  The whole
    /// batch is handed to the device before the first completion is awaited,
    /// so a device with queue depth services the entries concurrently
    /// instead of one round trip at a time.  Free functions because they need
    /// nothing private from `file` - a mount drives its backing device
    /// directly, without going through a file contract.
    core::task<i64> submit_read_batch(file& node, span<const buffer_at> entries,
                                      core::cltoken token, bool nonblock,
                                      const void* call_context = nullptr,
                                      bool        uncached     = false);
    core::task<i64> submit_write_batch(file& node, span<const buffer_at> entries,
                                       core::cltoken token, bool nonblock,
                                       const void* call_context = nullptr,
                                       bool        uncached     = false);
} // namespace astia::fs
