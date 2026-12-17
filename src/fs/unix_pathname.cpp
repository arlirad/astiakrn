#include "unix_pathname.hpp"

#include <astia/api/errno.h>
#include <astia/core/spinlock.hpp>
#include <astia/strings.hpp>

namespace astia::fs {
    namespace {
        struct entry {
            bool            used{};
            char            path[path_max]{};
            mm::shptr<file> endpoint;
            mount*          owner{};
            file_mode       mode{file_type::socket, file_permissions(0777)};
            uid_t           uid{};
            gid_t           gid{};
        };

        using entry_table = entry[max_unix_paths];

        entry_table& unix_path_entries() {
            static entry_table value;

            return value;
        }

        core::spinlock lock;

        bool parent_of(const char* directory, const char* path, u32& start);
        u32  path_length(const char* path);

        /// Join `prefix` with the component run starting at `tail` (which
        /// follows the prefix's trailing slash).  Fails, leaving `out`
        /// untouched, when the result would not fit.
        bool join_prefix(char* out, u32 capacity, const char* prefix, const char* tail);
    }

    long register_unix_path(const char* canonical, const mm::shptr<file>& endpoint,
                            uid_t uid, gid_t gid) {
        if (!canonical || !endpoint || canonical[0] != '/')
            return -EINVAL;

        u32 length = 0;

        while (canonical[length]) {
            if (length + 1 >= path_max)
                return -ENAMETOOLONG;

            ++length;
        }

        mount* owner = retain_mount_for_unix_path(canonical);
        if (!owner)
            return -ENOENT;

        long result = 0;

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && string_equal(item.path, canonical)) {
                result = -EADDRINUSE;

                break;
            }
        }

        entry* free = nullptr;

        if (!result) {
            for (auto& item : unix_path_entries()) {
                if (!item.used) {
                    free = &item;

                    break;
                }
            }

            if (!free)
                result = -ENFILE;
        }

        if (!result) {
            free->used     = true;
            free->endpoint = endpoint;
            free->owner    = owner;
            free->uid      = uid;
            free->gid      = gid;

            for (u32 i = 0; i <= length; ++i) {
                free->path[i] = canonical[i];
            }
        }

        guard.unlock();

        if (result)
            release_mount_reference(owner);

        return result;
    }

    long lookup_unix_path(const char* canonical, mm::shptr<file>& endpoint) {
        if (!canonical || canonical[0] != '/')
            return -EINVAL;

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && string_equal(item.path, canonical)) {
                endpoint = item.endpoint;

                return endpoint ? 0 : -ECONNREFUSED;
            }
        }

        return -ENOENT;
    }

    void unregister_unix_path(file* endpoint) {
        if (!endpoint)
            return;

        mount* owner = nullptr;

        {
            core::spinlock_guard guard(lock);

            for (auto& item : unix_path_entries()) {
                if (item.used && item.endpoint.get() == endpoint) {
                    owner = item.owner;
                    item  = entry{};

                    break;
                }
            }
        }

        if (owner)
            release_mount_reference(owner);
    }

    long remove_unix_path(const char* canonical, mount* owner, bool directory) {
        if (!canonical || !owner)
            return -EINVAL;

        mount* held = nullptr;

        {
            core::spinlock_guard guard(lock);

            for (auto& item : unix_path_entries()) {
                if (!item.used || item.owner != owner)
                    continue;

                if (string_equal(item.path, canonical)) {
                    if (directory)
                        return -ENOTDIR;

                    held = item.owner;
                    item = entry{};

                    break;
                }

                if (directory) {
                    u32 start = 0;

                    if (parent_of(canonical, item.path, start))
                        return -ENOTEMPTY;
                }
            }
        }

        if (!held)
            return 0;

        release_mount_reference(held);

        return 1;
    }

    long rename_unix_path(const char* old_path, const char* new_path, mount* owner,
                          unix_rename_record* record) {
        if (!old_path || !new_path || !owner)
            return -EINVAL;

        if (record)
            record->count = 0;

        if (string_equal(old_path, new_path))
            return 0;

        // Moving the namespace root is a backend decision; never rewrite the
        // whole registry before that backend call can fail.
        if (string_equal(old_path, "/"))
            return 0;

        mount* replaced = nullptr;

        long result = 0;

        {
            core::spinlock_guard guard(lock);
            entry*               source = nullptr;
            entry*               target = nullptr;

            bool has_children    = false;
            bool target_occupied = false;

            for (auto& item : unix_path_entries()) {
                if (!item.used || item.owner != owner)
                    continue;

                if (string_equal(item.path, old_path))
                    source = &item;

                if (string_equal(item.path, new_path))
                    target = &item;

                u32 start = 0;

                if (parent_of(old_path, item.path, start))
                    has_children = true;

                start = 0;

                if (parent_of(new_path, item.path, start))
                    target_occupied = true;
            }

            if (source) {
                // A bound socket has no backend node, so the caller must not
                // move one.  A path that is really a directory cannot be
                // overwritten by a file.
                if (target_occupied)
                    return -EISDIR;

                if (target == source)
                    return 0;

                const u32 length = path_length(new_path);
                if (length >= path_max)
                    return -ENAMETOOLONG;

                if (target) {
                    replaced         = target->owner;
                    target->endpoint = {};
                    target->owner    = nullptr;
                    target->used     = false;
                }

                for (u32 i = 0; i <= length; ++i) {
                    source->path[i] = new_path[i];
                }

                result = 1;
            }
            else if (has_children) {
                // The backend rejects a move into itself; do it before any
                // registry key changes so the failure is side-effect free.
                u32 child_start = 0;

                if (parent_of(old_path, new_path, child_start))
                    return -EINVAL;

                if (target)
                    return -ENOTDIR;

                if (target_occupied)
                    return -ENOTEMPTY;

                char joined[path_max]{};

                for (auto& item : unix_path_entries()) {
                    if (!item.used || item.owner != owner)
                        continue;

                    u32 start = 0;

                    if (!parent_of(old_path, item.path, start))
                        continue;

                    if (!join_prefix(joined, sizeof joined, new_path, item.path + start))
                        return -ENAMETOOLONG;
                }

                for (auto& item : unix_path_entries()) {
                    if (!item.used || item.owner != owner)
                        continue;

                    u32 start = 0;

                    if (!parent_of(old_path, item.path, start))
                        continue;

                    if (!join_prefix(joined, sizeof joined, new_path, item.path + start))
                        continue;

                    const u32 length = path_length(joined);

                    for (u32 n = 0; n <= length; ++n) {
                        item.path[n] = joined[n];
                    }

                    if (record && record->count < max_unix_paths)
                        record->endpoints[record->count++] = item.endpoint.get();
                }

                result = 2;
            }
        }

        if (replaced)
            release_mount_reference(replaced);

        return result;
    }

    void restore_unix_path(const char* new_prefix, const char* old_prefix, mount* owner,
                           const unix_rename_record& record) {
        if (!new_prefix || !old_prefix || !owner || record.count == 0)
            return;

        core::spinlock_guard guard(lock);

        for (u32 i = 0; i < record.count; ++i) {
            file* endpoint = record.endpoints[i];
            if (!endpoint)
                continue;

            for (auto& item : unix_path_entries()) {
                if (!item.used || item.owner != owner || item.endpoint.get() != endpoint)
                    continue;

                if (string_equal(item.path, new_prefix)) {
                    const u32 length = path_length(old_prefix);
                    if (length >= path_max)
                        continue;

                    for (u32 n = 0; n <= length; ++n) {
                        item.path[n] = old_prefix[n];
                    }

                    continue;
                }

                u32 start = 0;

                if (!parent_of(new_prefix, item.path, start))
                    continue;

                char joined[path_max]{};

                if (!join_prefix(joined, sizeof joined, old_prefix, item.path + start))
                    continue;

                const u32 length = path_length(joined);

                for (u32 n = 0; n <= length; ++n) {
                    item.path[n] = joined[n];
                }
            }
        }
    }

    namespace {
        bool parent_of(const char* directory, const char* path, u32& start) {
            u32 n = 0;

            while (directory[n]) {
                ++n;
            }

            if (n == 1) {
                if (path[0] != '/')
                    return false;

                start = 1;
            }
            else {
                for (u32 i = 0; i < n; ++i) {
                    if (path[i] != directory[i])
                        return false;
                }

                if (path[n] != '/')
                    return false;

                start = n + 1;
            }

            return path[start] != '\0';
        }

        u32 path_length(const char* path) {
            u32 length = 0;

            while (path[length]) {
                ++length;
            }

            return length;
        }

        bool join_prefix(char* out, u32 capacity, const char* prefix, const char* tail) {
            const u32 prefix_length = path_length(prefix);
            const u32 tail_length   = path_length(tail);
            const u32 separator     = prefix_length == 1 ? 0 : 1;

            if (prefix_length + separator + tail_length + 1 > capacity)
                return false;

            u32 at = 0;

            for (u32 i = 0; i < prefix_length; ++i) {
                out[at++] = prefix[i];
            }

            if (separator != 0)
                out[at++] = '/';

            for (u32 i = 0; i < tail_length; ++i) {
                out[at++] = tail[i];
            }

            out[at] = '\0';

            return true;
        }
    }

    file_type unix_node_type(const char* canonical, mount* owner) {
        if (!canonical || !owner)
            return directory_unknown;

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical))
                return directory_sock;
        }

        return directory_unknown;
    }

    file_mode unix_node_mode(const char* canonical, mount* owner) {
        if (!canonical || !owner)
            return {};

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical))
                return item.mode;
        }

        return {};
    }

    uid_t unix_node_uid(const char* canonical, mount* owner) {
        if (!canonical || !owner)
            return {};

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical))
                return item.uid;
        }

        return {};
    }

    gid_t unix_node_gid(const char* canonical, mount* owner) {
        if (!canonical || !owner)
            return {};

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical))
                return item.gid;
        }

        return {};
    }

    long unix_chmod_path(const char* canonical, mount* owner,
                         file_permissions permissions) {
        if (!canonical || !owner)
            return -EINVAL;

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical)) {
                item.mode = file_mode(file_type::socket, permissions);

                return 0;
            }
        }

        return -ENOENT;
    }

    long unix_chown_path(const char* canonical, mount* owner, uid_t uid, gid_t gid) {
        if (!canonical || !owner)
            return -EINVAL;

        core::spinlock_guard guard(lock);

        for (auto& item : unix_path_entries()) {
            if (item.used && item.owner == owner && string_equal(item.path, canonical)) {
                item.uid = uid;
                item.gid = gid;

                return 0;
            }
        }

        return -ENOENT;
    }

    long read_unix_directory(const char* directory, mount* owner, u64 index,
                             astia::span<char> name, file_type* type, u64* inode) {
        if (!directory || !owner || name.data() == nullptr || name.empty() || !type)
            return -EINVAL;

        core::spinlock_guard guard(lock);

        u64 ordinal = 0;

        for (auto& item : unix_path_entries()) {
            if (!item.used || item.owner != owner)
                continue;

            u32 start = 0;

            if (!parent_of(directory, item.path, start))
                continue;

            u32 end = start;

            while (item.path[end] && item.path[end] != '/') {
                ++end;
            }

            if (item.path[end] != '\0')
                continue;

            // A pathname record is one directory entry; duplicate prefixes
            // cannot occur because bind names are unique.
            if (ordinal++ != index)
                continue;

            if (end - start + 1 > name.size())
                return -ENAMETOOLONG;

            for (u32 i = start; i < end; ++i) {
                name.data()[i - start] = item.path[i];
            }

            name.data()[end - start] = '\0';
            *type                    = directory_sock;

            if (inode != nullptr)
                *inode = 0;

            return 1;
        }

        return 0;
    }
}
