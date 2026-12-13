#include "tmpfs_internal.hpp"

namespace astia::fs::filesystems {
    file_type tmpfs_mount::node_type_sync(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        return node_type_unlocked(path);
    }

    file_type tmpfs_mount::node_type_unlocked(const char* path) const {
        if (path == nullptr || path[0] != '/')
            return directory_unknown;

        if (string_equal(path, "/"))
            return directory_dir;

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).directory ? directory_dir
                                       : (at(i).mode.is_symlink()
                                              ? directory_lnk
                                              : (at(i).mode.is_fifo() ? directory_fifo
                                                                      : directory_reg));
        }

        return directory_unknown;
    }

    file_mode tmpfs_mount::node_mode(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return {};

        if (string_equal(path, "/"))
            return file_mode(file_type::directory, readonly_directory_permissions);

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).target ? at(i).target->mode() : at(i).mode;
        }

        return {};
    }

    u64 tmpfs_mount::node_inode(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return 0;

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).target ? at(i).target->inode() : 0;
        }

        return 0;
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
            if (!at(i).used || !at(i).directory || !at(i).target)
                continue;

            if (at(i).target->inode() != inode)
                continue;

            u32 length = 0;

            while (at(i).path[length] != '\0') {
                ++length;
            }

            if (length + 1 > capacity)
                return -ENAMETOOLONG;

            for (u32 j = 0; j <= length; ++j) {
                buffer[j] = at(i).path[j];
            }

            return 0;
        }

        return -ENOENT;
    }

    uid_t tmpfs_mount::node_uid(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).target ? at(i).target->uid() : uid_t{};
        }

        return {};
    }

    gid_t tmpfs_mount::node_gid(const char* path) const {
        core::spinlock_guard guard(_namespace_lock);

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).target ? at(i).target->gid() : gid_t{};
        }

        return {};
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

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path))
                return at(i).target ? at(i).target->timestamps() : file_timestamps{};
        }

        return {};
    }

    void tmpfs_mount::mark_directory_accessed_locked(const char* path) {
        u64 sec  = 0;
        u64 nsec = 0;

        if (string_equal(path, "/")) {
            if (_root_times.atime_sec == 0 && _root_times.mtime_sec == 0 &&
                _root_times.ctime_sec == 0)
                _root_times = current_timestamps();

            if (realtime_now(sec, nsec)) {
                _root_times.atime_sec  = sec;
                _root_times.atime_nsec = nsec;
            }

            return;
        }

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (!at(i).used || !string_equal(at(i).path, path))
                continue;

            if (at(i).target)
                (void) at(i).target->accessed();

            return;
        }
    }

    long tmpfs_mount::chmod_sync(const char* path, file_permissions permissions) {
        return chmod_verified_sync(path, 0, permissions);
    }

    long tmpfs_mount::chmod_verified_sync(const char* path, u64 inode,
                                          file_permissions permissions) {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        if (string_equal(path, "/"))
            return 0; /* mount root is not an entry */

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (at(i).used && string_equal(at(i).path, path)) {
                if (inode != 0 && (!at(i).target || at(i).target->inode() != inode))
                    return -EAGAIN;

                at(i).mode = at(i).mode.chmod(permissions);

                if (at(i).target)
                    at(i).target->set_mode(at(i).mode);

                return 0;
            }
        }

        return -ENOENT;
    }

    long tmpfs_mount::chown_sync(const char* path, uid_t uid, gid_t gid) {
        return chown_verified_sync(path, 0, uid, gid);
    }

    long tmpfs_mount::chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                          gid_t gid) {
        core::spinlock_guard guard(_namespace_lock);

        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        for (u32 i = 0; i < node_capacity(); ++i) {
            if (!at(i).used || !string_equal(at(i).path, path))
                continue;

            if (!at(i).target)
                return -ENOENT;

            if (inode != 0 && at(i).target->inode() != inode)
                return -EAGAIN;

            return at(i).target->chown(uid, gid);
        }

        return -ENOENT;
    }
} // namespace astia::fs::filesystems
