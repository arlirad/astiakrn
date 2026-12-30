#pragma once

#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/error.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/share.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

#include "contracts.hpp"
#include "file.hpp"
#include "types.hpp"

namespace astia::fs {
    class device_node_lease;

    namespace detail {
        /// Heap-backed descriptor path.  A user-provided default constructor
        /// deliberately leaves `text` uninitialized; set_path() fills it.
        struct path_buffer {
            path_buffer() {}

            char text[path_max];
        };

        /// Drive a control task that every current backend completes without
        /// suspending.  A backend that does suspend reports -EAGAIN; callers
        /// that can wait should await the contract directly.
        template <typename T>
        optional<T> await_now(core::task<T> task) {
            task.resume();

            if (!task.done())
                return error_t::eagain;

            if (task.failed())
                return task.error();

            return *task.value();
        }
    } // namespace detail

    /// One open file description.  Separate opens create separate
    /// instances; dup/dup2 in the ABI layer share this object.  The
    /// underlying file/device object remains shared by all opens.
    class open_file {
        public:
        open_file(const mm::shptr<file>& parent, u32 flags)
            : _parent(parent), _flags(open_file_status_from_aio(flags)) {
            if (_parent)
                _parent->bind_self(_parent);
        }

        open_file(const mm::shptr<file>& parent, open_file_status_flags flags)
            : _parent(parent), _flags(static_cast<u32>(flags)) {
            if (_parent)
                _parent->bind_self(_parent);
        }

        /* Each descriptor copy owns a lifetime hook.  The backing file is
           shared, but every fd must release one pipe endpoint on close. */
        open_file(const open_file& other)
            : _parent(other._parent), _position(other._position),
              _position_state(other.position_state()), _flags(other._flags),
              _mode(other._mode), _path(other._path), _mount(other._mount),
              _node_lease(other._node_lease) {
            if (_parent)
                _parent->duplicate(_flags);
        }

        open_file(const char* path, file_mode mode) : _flags(0), _mode(mode) {
            set_path(path);
        }

        ~open_file();

        /// Synchronous kernel-internal compatibility adapters. They submit
        /// through the same request path and return -EAGAIN if the file parks;
        /// callers that may wait use read()/write() below instead.
        long read(void* buf, u32 len, u64 offset = offset_current);
        long write(const void* buf, u32 len, u64 offset = offset_current);
        /// Async vector I/O.  Resolves offset_current/append once, walks the
        /// buffer list through the file's device-facing submit, and advances
        /// the shared position by the bytes moved.
        core::task<i64> readv(span<const buffer> buffers, u64 offset = offset_current,
                              core::cltoken token = {});
        core::task<i64> writev(span<const buffer> buffers, u64 offset = offset_current,
                               core::cltoken token = {}, u64 file_size_limit = ~u64{0});
        core::task<i64> read(span<u8> buffer, u64 offset = offset_current,
                             core::cltoken token = {});
        core::task<i64> write(span<const u8> buffer, u64 offset = offset_current,
                              core::cltoken token = {});
        core::task<i64> read_exact(span<u8> buffer, u64 offset = offset_current,
                                   core::cltoken token = {});
        long            seek(i64 offset, i32 whence);
        long            submit(io::request& request);

        /// Forward cancellation bookkeeping to the backing file, which owns
        /// the parked tables and releases the entry there.
        void cancel(io::request& request) {
            if (_parent)
                _parent->cancel(request);
        }

        /// Release the unused tail of an append reservation once the
        /// operation has finished.  `base` is the reserved offset and
        /// `written` the bytes the device actually stored, which may be
        /// short of what was reserved.
        void commit_append(u64 base, long written);

        void commit_append(io::request& request, long written) {
            if (!request.append_reserved())
                return;

            request.append_reserved(false);

            commit_append(request.append_base(), written);
        }

        u32 poll(u32 events) const;

        u32 flags() const {
            return _flags;
        }

        void set_status_flags(u32 flags) {
            _flags = (_flags & ~open_file_status_mask) | (flags & open_file_status_mask);
        }

        long ioctl(u64 request, void* argp, usz size);
        bool ioctl_layout(u64 request, ioctl_layout& layout) const;
        long ioctl_with_user(u64 request, void* argp, usz size, ioctl_user_access& access,
                             core::cltoken token = {});
        long acquire_controlling_terminal(i32 group);
        long size() const;

        u32 block_size() const {
            return _parent ? _parent->block_size() : 0;
        }

        u32 max_transfer() const {
            return _parent ? _parent->max_transfer() : 0;
        }

        long             truncate_sync(u64 length);
        core::task<long> truncate(u64 length);
        /// Reserve space for [offset, offset + length); mode 0 only.
        core::task<long> fallocate(u64 offset, u64 length, u32 mode);

        /// The reason `truncate()` must fail before touching backend
        /// storage, or 0 when the backend may perform the request.  Only a
        /// regular file is truncatable: a directory is -EISDIR and any other
        /// node type -EINVAL.  Descriptor access mode is the syscall layer's
        /// concern, so a kernel-internal truncate still reaches a read-only
        /// backend and reports its own error.
        long truncate_error() const {
            if (!_parent)
                return -EBADF;

            const file_mode mode = _parent->mode();

            if (mode.is_directory())
                return -EISDIR;

            if (!mode.is_regular())
                return -EINVAL;

            return 0;
        }

        long sync() {
            if (!_parent)
                return -EBADF;

            auto contract = _parent->as_syncable();
            if (!contract)
                return -EINVAL;

            auto result = detail::await_now(contract->sync({}));

            return result ? static_cast<long>(result.value) : error_errno(result.error);
        }

        long chmod(file_permissions permissions);
        long sync_mapping(mm::phys_region* mapping, u64 offset, u64 length, u32 flags);
        mm::phys_region* mapping() const;
        mm::phys_region* mapping_at(u64 file_offset, u64& region_offset) const;
        file_mode        mode() const;

        /// Metadata of the node this description is bound to.  Every accessor
        /// reads the same backing object as mode(), so an access decision can
        /// take its mode, owner, group, and identity from one subject instead
        /// of reaching for parent().  A path-only handle has no backing node;
        /// it reports the neutral owner and identity, so callers still apply
        /// the other-permission bits rather than skipping the decision.
        uid_t uid() const {
            return _parent ? _parent->uid() : uid_t{};
        }

        gid_t gid() const {
            return _parent ? _parent->gid() : gid_t{};
        }

        u64 inode() const {
            return _parent ? _parent->inode() : 0;
        }

        const char* path() const {
            return _path ? _path->text : nullptr;
        }

        void set_path(const char* path);
        void attach_mount(mount* owner);

        void attach_node_lease(mm::shptr<device_node_lease> lease) {
            _node_lease = static_cast<mm::shptr<device_node_lease>&&>(lease);
        }

        mount* mount_owner() const {
            return _mount.get();
        }

        mm::shptr<mount> mount_reference() const {
            return _mount;
        }

        mm::shptr<file> parent() const {
            return _parent;
        }

        file_timestamps timestamps() const;

        /// Mark the backing node's access time for update.
        long accessed() const;

        u64 mtime_sec() const;
        u64 mtime_nsec() const;

        private:
        struct shared_position {
            explicit shared_position(u64 initial) : value(initial) {}

            u64            value;
            u64            reserve_serial     = 0;
            u64            append_position    = 0;
            bool           append_initialized = false;
            u32            append_inflight    = 0;
            core::spinlock lock;
        };

        struct position_reservation {
            u64 base   = 0;
            u64 length = 0;
            u64 serial = 0;
        };

        mm::shptr<shared_position> position_state() const {
            core::spinlock_guard guard(_position_init_lock);

            if (!_position_state) {
                auto state = mm::share<shared_position>(_position);
                if (state)
                    _position_state = state;
            }

            return _position_state;
        }

        /// Reserve a range of the shared position before the transfer starts.
        /// Every concurrent caller on this description gets a disjoint range,
        /// so no two reads or writes can resolve to the same bytes.
        bool reserve_position(u64 length, position_reservation& reservation) {
            auto state = position_state();
            if (!state) {
                if (length > ~u64{0} - _position)
                    return false;

                reservation.base   = _position;
                reservation.length = length;
                reservation.serial = 0;
                _position += length;

                return true;
            }

            core::spinlock_guard guard(state->lock);

            if (length > ~u64{0} - state->value)
                return false;

            reservation.base   = state->value;
            reservation.length = length;
            reservation.serial = ++state->reserve_serial;
            state->value += length;

            return true;
        }

        /// Return the unused tail of a reservation.  Only the most recent
        /// reservation owns the position's tail, so an earlier short
        /// completion leaves the offset where the later range put it.
        void commit_position(const position_reservation& reservation, i64 moved) {
            const u64 used = moved > 0 ? static_cast<u64>(moved) : 0;

            if (used >= reservation.length)
                return;

            auto state = position_state();
            if (!state) {
                _position = reservation.base + used;

                return;
            }

            core::spinlock_guard guard(state->lock);

            if (reservation.serial != state->reserve_serial)
                return;

            state->value = reservation.base + used;
        }

        /// Publish an append result without ever moving the position back:
        /// reservations are handed out in ascending order.
        void publish_position(u64 end) {
            auto state = position_state();
            if (!state) {
                if (end > _position)
                    _position = end;

                return;
            }

            core::spinlock_guard guard(state->lock);

            if (end > state->value)
                state->value = end;
        }

        u64 current_position() const {
            auto state = position_state();
            if (!state)
                return _position;

            core::spinlock_guard guard(state->lock);

            return state->value;
        }

        void set_position(u64 value) {
            auto state = position_state();
            if (!state) {
                _position = value;

                return;
            }

            core::spinlock_guard guard(state->lock);

            state->value = value;
        }

        long reserve_append(u32 length, u64* offset);

        bool access_allows(io::direction direction) const {
            if (!_parent)
                return true;

            const file_mode mode = _parent->mode();

            if (!mode.is_character_device() && !mode.is_block_device())
                return true;

            return direction == io::direction::input ? open_file_readable(_flags)
                                                     : open_file_writable(_flags);
        }

        mm::shptr<file>                    _parent;
        u64                                _position = 0;
        mutable mm::shptr<shared_position> _position_state;
        mutable core::spinlock             _position_init_lock;
        u32                                _flags;
        file_mode                          _mode{};
        mm::shptr<detail::path_buffer>     _path;
        mm::shptr<mount>                   _mount;
        mm::shptr<device_node_lease>       _node_lease;
    };

    static_assert(sizeof(open_file) < path_max,
                  "open_file must not embed its path buffer");
} // namespace astia::fs
