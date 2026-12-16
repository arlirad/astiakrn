#include <astia/api/errno.h>
#include <astia/core/task.hpp>
#include <astia/fs/mount.hpp>

namespace astia::fs {
    mount::~mount() = default;

    mm::shptr<open_file> mount::open_sync(const char* path, u32 flags, long* error) {
        (void) path;
        (void) flags;
        (void) error;

        return {};
    }

    ASTIA_NO_VPTR
    core::task<mm::shptr<open_file>> mount::open(const char* path, u32 flags, long* error,
                                                 core::cltoken token) {
        if (token.canceled()) {
            if (error != nullptr)
                *error = -ECANCELED;

            co_return {};
        }

        co_return open_sync(path, flags, error);
    }

    mm::shptr<open_file> mount::open_verified_sync(const char* path, u32 flags, u64 inode,
                                                   long* error) {
        auto result = open_sync(path, flags, error);
        if (!result)
            return {};

        // Backends whose file objects carry no inode (initrd, devfs) cannot
        // prove the binding; they are either immutable or re-check access
        // themselves, so an unavailable identity is not a mismatch.
        const u64 actual = result->parent() ? result->parent()->inode() : 0;

        if (inode != 0 && actual != 0 && actual != inode) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        return result;
    }

    mm::shptr<open_file> mount::open_creating_sync(const char* path, u32 flags,
                                                   const creation_attributes& attributes,
                                                   long*                      error) {
        (void) attributes;

        return open_sync(path, flags, error);
    }

    mm::shptr<open_file>
    mount::open_creating_verified_sync(const char* path, u32 flags, u64 inode,
                                       const creation_attributes& attributes,
                                       long*                      error) {
        (void) attributes;

        return open_verified_sync(path, flags, inode, error);
    }

    long mount::read_directory_sync(const char*, u64, char*, u32, file_type*, u64*) {
        return -ENOSYS;
    }

    long mount::read_directory_node_sync(u64 inode, u64 index, char* name, u32 capacity,
                                         file_type* type, u64* out_inode) {
        char path[path_max]{};

        const long rc = node_path(inode, path, sizeof path);
        if (rc < 0)
            return rc;

        return read_directory_sync(path, index, name, capacity, type, out_inode);
    }

    long mount::mkdir_sync(const char*, const creation_attributes&) {
        return -ENOSYS;
    }

    long mount::mkfifo_sync(const char*, const creation_attributes&) {
        return -ENOSYS;
    }

    long mount::unlink_sync(const char*, bool) {
        return -ENOSYS;
    }

    long mount::unlink_verified_sync(const char* path, bool directory, u64 inode) {
        if (inode != 0) {
            const u64 actual = node_inode(path);

            if (actual != 0 && actual != inode)
                return -EAGAIN;
        }

        return unlink_sync(path, directory);
    }

    long mount::rename_sync(const char*, const char*) {
        return -ENOSYS;
    }

    long mount::rename_verified_sync(const char* old_path, const char* new_path,
                                     u64 inode) {
        if (inode != 0) {
            const u64 actual = node_inode(old_path);

            if (actual != 0 && actual != inode)
                return -EAGAIN;
        }

        return rename_sync(old_path, new_path);
    }

    long mount::link_sync(const char*, const char*) {
        return -ENOSYS;
    }

    file_type mount::node_type_sync(const char*) const {
        return directory_unknown;
    }

    ASTIA_NO_VPTR
    core::task<file_type> mount::node_type(const char* path, core::cltoken token) const {
        if (token.canceled())
            co_return directory_unknown;

        co_return node_type_sync(path);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::node_info(const char* path, node_metadata& info,
                                      core::cltoken token) const {
        if (token.canceled())
            co_return -ECANCELED;

        const file_type type = node_type_sync(path);
        if (type == directory_unknown)
            co_return -ENOENT;

        info.type       = type;
        info.mode       = node_mode(path);
        info.inode      = node_inode(path);
        info.device     = device();
        info.nlink      = 1;
        info.uid        = node_uid(path);
        info.gid        = node_gid(path);
        info.timestamps = node_timestamps(path);

        co_return 0;
    }

    ASTIA_NO_VPTR
    core::task<long> mount::read_symlink(const char* path, char* buffer, u32 capacity,
                                         core::cltoken token) const {
        if (token.canceled())
            co_return -ECANCELED;

        co_return readlink_sync(path, buffer, capacity);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::read_directory(const char* path, u64 index, char* name,
                                           u32 capacity, file_type* type, u64* inode,
                                           core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return read_directory_sync(path, index, name, capacity, type, inode);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::read_directory_node(u64 inode, u64 index, char* name,
                                                u32 capacity, file_type* type,
                                                u64* out_inode, core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return read_directory_node_sync(inode, index, name, capacity, type, out_inode);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::mkdir(const char* path, const creation_attributes& attributes,
                                  core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return mkdir_sync(path, attributes);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::mkfifo(const char*                path,
                                   const creation_attributes& attributes,
                                   core::cltoken              token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return mkfifo_sync(path, attributes);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::unlink(const char* path, bool directory,
                                   core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return unlink_sync(path, directory);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::unlink_verified(const char* path, bool directory, u64 inode,
                                            core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return unlink_verified_sync(path, directory, inode);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::symlink(const char* target, const char* path,
                                    const creation_attributes& attributes,
                                    core::cltoken              token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return symlink_sync(target, path, attributes);
    }

    ASTIA_NO_VPTR
    core::task<mm::shptr<open_file>> mount::open_verified(const char* path, u32 flags,
                                                          u64 inode, long* error,
                                                          core::cltoken token) {
        if (token.canceled()) {
            if (error != nullptr)
                *error = -ECANCELED;

            co_return {};
        }

        co_return open_verified_sync(path, flags, inode, error);
    }

    ASTIA_NO_VPTR
    core::task<mm::shptr<open_file>>
    mount::open_creating(const char* path, u32 flags,
                         const creation_attributes& attributes, long* error,
                         core::cltoken token) {
        if (token.canceled()) {
            if (error != nullptr)
                *error = -ECANCELED;

            co_return {};
        }

        co_return open_creating_sync(path, flags, attributes, error);
    }

    ASTIA_NO_VPTR
    core::task<mm::shptr<open_file>>
    mount::open_creating_verified(const char* path, u32 flags, u64 inode,
                                  const creation_attributes& attributes, long* error,
                                  core::cltoken token) {
        if (token.canceled()) {
            if (error != nullptr)
                *error = -ECANCELED;

            co_return {};
        }

        co_return open_creating_verified_sync(path, flags, inode, attributes, error);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::rename(const char* old_path, const char* new_path,
                                   core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return rename_sync(old_path, new_path);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::rename_verified(const char* old_path, const char* new_path,
                                            u64 inode, core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return rename_verified_sync(old_path, new_path, inode);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::link(const char* old_path, const char* new_path,
                                 core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return link_sync(old_path, new_path);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::chmod(const char* path, file_permissions permissions,
                                  core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return chmod_sync(path, permissions);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::chmod_verified(const char* path, u64 inode,
                                           file_permissions permissions,
                                           core::cltoken    token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return chmod_verified_sync(path, inode, permissions);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::chown(const char* path, uid_t uid, gid_t gid,
                                  core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return chown_sync(path, uid, gid);
    }

    ASTIA_NO_VPTR
    core::task<long> mount::chown_verified(const char* path, u64 inode, uid_t uid,
                                           gid_t gid, core::cltoken token) {
        if (token.canceled())
            co_return -ECANCELED;

        co_return chown_verified_sync(path, inode, uid, gid);
    }

    file_mode mount::node_mode(const char*) const {
        return {};
    }

    u64 mount::node_inode(const char*) const {
        return 0;
    }

    long mount::node_path(u64, char*, u32) const {
        return -ENOENT;
    }

    uid_t mount::node_uid(const char*) const {
        return {};
    }

    gid_t mount::node_gid(const char*) const {
        return {};
    }

    file_timestamps mount::node_timestamps(const char*) const {
        return {};
    }

    long mount::chmod_sync(const char*, file_permissions) {
        return -ENOSYS;
    }

    long mount::chmod_verified_sync(const char* path, u64 inode,
                                    file_permissions permissions) {
        if (inode != 0 && node_inode(path) != inode)
            return -EAGAIN;

        return chmod_sync(path, permissions);
    }

    long mount::chown_sync(const char*, uid_t, gid_t) {
        return -ENOSYS;
    }

    long mount::chown_verified_sync(const char* path, u64 inode, uid_t uid, gid_t gid) {
        (void) inode;

        return chown_sync(path, uid, gid);
    }

    long mount::symlink_sync(const char*, const char*, const creation_attributes&) {
        return -ENOSYS;
    }

    long mount::readlink_sync(const char*, char*, u32) const {
        return -ENOSYS;
    }
} // namespace astia::fs
