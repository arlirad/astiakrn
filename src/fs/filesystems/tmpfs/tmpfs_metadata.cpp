#include "tmpfs_internal.hpp"

namespace astia::fs::filesystems {
    file_type tmpfs_mount::node_type_sync(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        return node_type_unlocked(path);
    }

    file_type tmpfs_mount::node_type_unlocked(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return directory_unknown;

        const entry* found = lookup_locked(path);
        if (found == nullptr)
            return directory_unknown;

        if (found->directory)
            return directory_dir;

        return found->mode.is_symlink()
                   ? directory_lnk
                   : (found->mode.is_fifo() ? directory_fifo : directory_reg);
    }

    file_mode tmpfs_mount::node_mode(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return {};

        const entry* found = lookup_locked(path);
        if (found == nullptr)
            return {};

        if (found == &root_locked())
            return file_mode(file_type::directory, readonly_directory_permissions);

        return found->target ? found->target->mode() : found->mode;
    }

    u64 tmpfs_mount::node_inode(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return 0;

        const entry* found = lookup_locked(path);

        if (found == nullptr || found == &root_locked())
            return 0;

        return found->target ? found->target->inode() : 0;
    }

    long tmpfs_mount::node_path(u64 inode, char* buffer, u32 capacity) const {
        if (buffer == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_namespace_lock);

        return path_for_inode_locked(inode, buffer, capacity);
    }

    long tmpfs_mount::path_for_inode_locked(u64 inode, char* buffer, u32 capacity) const {
        if (inode == 0) {
            if (capacity < 2)
                return -ENAMETOOLONG;

            buffer[0] = '/';
            buffer[1] = '\0';

            return 0;
        }

        for (u32 i = 0; i < node_capacity(); ++i) {
            const entry& value = at(i);

            if (!value.used || !value.directory || !value.target)
                continue;

            if (value.target->inode() != inode)
                continue;

            return build_path_locked(value, buffer, capacity) ? 0 : -ENAMETOOLONG;
        }

        return -ENOENT;
    }

    uid_t tmpfs_mount::node_uid(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        const entry* found = lookup_locked(path);

        if (found == nullptr || !found->target)
            return {};

        return found->target->uid();
    }

    gid_t tmpfs_mount::node_gid(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        const entry* found = lookup_locked(path);

        if (found == nullptr || !found->target)
            return {};

        return found->target->gid();
    }

    file_timestamps tmpfs_mount::node_timestamps(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return {};

        if (string_equal(path, "/")) {
            if (_root_times.atime_sec == 0 && _root_times.mtime_sec == 0 &&
                _root_times.ctime_sec == 0)
                _root_times = current_timestamps();

            return _root_times;
        }

        const entry* found = lookup_locked(path);
        if (found == nullptr)
            return {};

        return found->target ? found->target->timestamps() : file_timestamps{};
    }

    void tmpfs_mount::mark_directory_accessed_locked(entry& value) {
        u64 sec  = 0;
        u64 nsec = 0;

        if (&value == &root_locked()) {
            if (_root_times.atime_sec == 0 && _root_times.mtime_sec == 0 &&
                _root_times.ctime_sec == 0)
                _root_times = current_timestamps();

            if (realtime_now(sec, nsec)) {
                _root_times.atime_sec  = sec;
                _root_times.atime_nsec = nsec;
            }

            return;
        }

        if (value.target)
            (void) value.target->accessed();
    }

    long tmpfs_mount::chmod_sync(const char* path, file_permissions permissions) {
        return chmod_verified_sync(path, 0, permissions);
    }

    long tmpfs_mount::chmod_verified_sync(const char* path, u64 inode,
                                          file_permissions permissions) {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        entry* found = lookup_locked(path);
        if (found == nullptr)
            return -ENOENT;

        if (found == &root_locked())
            return 0; /* mount root has no entry */

        if (inode != 0 && (!found->target || found->target->inode() != inode))
            return -EAGAIN;

        found->mode = found->mode.chmod(permissions);

        if (found->target)
            found->target->set_mode(found->mode);

        return 0;
    }

    long tmpfs_mount::chown_sync(const char* path, uid_t uid, gid_t gid) {
        return chown_verified_sync(path, 0, uid, gid);
    }

    long tmpfs_mount::chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                          gid_t gid) {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        entry* found = lookup_locked(path);

        if (found == nullptr || !found->target)
            return -ENOENT;

        if (inode != 0 && found->target->inode() != inode)
            return -EAGAIN;

        return found->target->chown(uid, gid);
    }
} // namespace astia::fs::filesystems
