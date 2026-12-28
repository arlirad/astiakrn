#pragma once

#include <astia/api/errno.h>
#include <astia/fs/open_file.hpp>

#include "../../io/aio/dispatch.hpp"
#include "../../io/aio/memory.hpp"
#include "../../io/aio/ring.hpp"
#include "../../proc/mapping.hpp"
#include "../../proc/proc.hpp"
#include "../mapping.hpp"

namespace astia::io::aio::operations {
    using namespace ::astia::io::aio::ring;
    using ::astia::io::aio::dispatch::directory_listable;
    using ::astia::io::aio::dispatch::directory_listable_sync;
    using ::astia::io::aio::dispatch::file_for;
    using ::astia::io::aio::dispatch::file_size_limit_for;
    using ::astia::io::aio::dispatch::owner_of;
    using ::astia::io::aio::dispatch::owner_or_writable;
    using ::astia::io::aio::dispatch::owner_or_writable_sync;
    using ::astia::io::aio::dispatch::parent_searchable;
    using ::astia::io::aio::dispatch::parent_searchable_sync;
    using ::astia::io::aio::dispatch::parent_writable;
    using ::astia::io::aio::dispatch::parent_writable_sync;
    using ::astia::io::aio::dispatch::resolve_at;
    using ::astia::io::aio::dispatch::resolve_at_sync;
    using ::astia::io::aio::dispatch::resolve_path_for;
    using ::astia::io::aio::dispatch::sticky_directory_allows;
    using ::astia::io::aio::dispatch::sticky_directory_allows_sync;

    /// Copy a caller string into fixed kernel storage.  A missing terminator
    /// is only ENAMETOOLONG when the bounded source range is actually mapped;
    /// otherwise the failure is a bad pointer.
    inline long copy_user_string(proc::process* owner, char* destination, usz capacity,
                                 memory::user_ptr<char> source) {
        const span<char> buffer(destination, capacity);

        if (memory::copy_in_string(owner, buffer, source))
            return 0;

        return source.validate_for(owner, capacity) ? -ENAMETOOLONG : -EFAULT;
    }

    /// Copy the caller's path and resolve it in one coroutine: the 4 KiB
    /// path buffer lives only while the resolution runs instead of in the
    /// handler's frame for the operation's whole (parked) lifetime.
    inline core::task<long> resolve_user_path_at(proc::process* current, i32 dirfd,
                                                 memory::user_ptr<char> user_path,
                                                 char* resolved, usz capacity,
                                                 bool follow_final, core::cltoken token) {
        char path[fs::path_max];

        const long copy_rc = copy_user_string(current, path, sizeof path, user_path);
        if (copy_rc < 0)
            co_return copy_rc;

        auto result = co_await resolve_at(current, dirfd, path, resolved, capacity,
                                          follow_final, token);

        co_return result ? result.value : static_cast<long>(error_errno(result.error));
    }

    /// Read a symlink and copy it to the caller.  Same reason as above: the
    /// path-sized target buffer must not stay in the handler's frame.
    inline core::task<long> copy_symlink_to_user(proc::process* owner, const char* path,
                                                 u64 user_buffer, u32 user_capacity,
                                                 core::cltoken token) {
        char      target[fs::path_max]{};
        const u32 capacity = user_capacity < sizeof target
                                 ? user_capacity
                                 : static_cast<u32>(sizeof target);

        auto link_result = co_await fs::read_symlink(path, target, capacity, token);

        const long length = link_result
                                ? link_result.value
                                : static_cast<long>(error_errno(link_result.error));
        if (length < 0)
            co_return length;

        if (length != 0 &&
            !memory::copy_out_for(
                owner, span<u8>::bytes(user_buffer, static_cast<usz>(length)), target))
            co_return -EFAULT;

        co_return length;
    }

    /// Length of a symlink's target without keeping the buffer in the frame.
    inline core::task<long> symlink_target_size(const char* path, core::cltoken token) {
        char target[fs::path_max]{};

        auto link_result = co_await fs::read_symlink(path, target, sizeof target, token);

        co_return link_result ? link_result.value
                              : static_cast<long>(error_errno(link_result.error));
    }

    inline const char* path_only_path(const fs::open_file& handle) {
        return handle.parent() ? nullptr : handle.path();
    }

    inline uid_t handle_uid(const fs::open_file& handle) {
        if (handle.parent())
            return handle.parent()->uid();

        return handle.path() != nullptr ? fs::node_uid(handle.path()) : uid_t{};
    }

    inline gid_t handle_gid(const fs::open_file& handle) {
        if (handle.parent())
            return handle.parent()->gid();

        return handle.path() != nullptr ? fs::node_gid(handle.path()) : gid_t{};
    }

    inline u32 handle_nlink(const fs::open_file& handle) {
        return handle.parent() ? handle.parent()->nlink() : 1u;
    }

    /// Device identity reported as st_rdev for a character or block node.
    /// The VFS has no major/minor registry yet, so the node's stable
    /// filesystem identity is the number; every other file type reports 0.
    inline u64 node_rdev(const char* path) {
        if (path == nullptr)
            return 0;

        const fs::file_mode mode = fs::node_mode(path);

        if (!mode.is_character_device() && !mode.is_block_device())
            return 0;

        return fs::node_inode(path);
    }
} // namespace astia::io::aio::operations
