#pragma once

#include <astia/fs.hpp>
#include <astia/span.hpp>

namespace astia::fs {
    long      register_vfs_socket(const char* canonical, const mm::shptr<file>& endpoint,
                                  uid_t uid, gid_t gid, u64* generation = nullptr);
    long      lookup_vfs_socket(const char* canonical, mm::shptr<file>& endpoint);
    void      unregister_vfs_socket(file* endpoint, u64 generation = 0);
    file_type vfs_socket_type(const char* canonical, mount* owner);
    file_mode vfs_socket_mode(const char* canonical, mount* owner);
    uid_t     vfs_socket_uid(const char* canonical, mount* owner);
    gid_t     vfs_socket_gid(const char* canonical, mount* owner);
    long      vfs_socket_chmod(const char* canonical, mount* owner,
                               file_permissions permissions);
    long      vfs_socket_chown(const char* canonical, mount* owner, uid_t uid, gid_t gid);
    long      vfs_read_socket_directory(const char* directory, mount* owner, u64 index,
                                        astia::span<char> name, file_type* type, u64* inode);
    long      vfs_remove_socket(const char* canonical, mount* owner, bool directory);
    long      vfs_rename_socket(const char* old_path, const char* new_path, mount* owner,
                                unix_rename_record* record = nullptr);
    void vfs_restore_socket(const char* new_prefix, const char* old_prefix, mount* owner,
                            const unix_rename_record& record);
}
