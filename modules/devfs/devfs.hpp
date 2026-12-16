#pragma once

#include <astia/fs/filesystem.hpp>
#include <astia/fs/mount.hpp>

namespace astia::fs::filesystems {
    /// Mount implementation for the device namespace.  Node state itself is
    /// owned by the generic core registry; this class owns /dev policy:
    /// special names, permissions, pty synthesis, and metadata exposure.
    class devfs_mount final : public mount {
        public:
        mm::shptr<open_file> open_sync(const char* path, u32 flags,
                                       long* error = nullptr) override;
        mm::shptr<open_file> open_verified_sync(const char* path, u32 flags, u64 inode,
                                                long* error = nullptr) override;
        long read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                 file_type* type, u64* inode) override;
        file_type node_type_sync(const char* path) const override;
        file_mode node_mode(const char* path) const override;
        u64       node_inode(const char* path) const override;
        uid_t     node_uid(const char* path) const override;
        gid_t     node_gid(const char* path) const override;
        long      chmod_sync(const char* path, file_permissions permissions) override;
        long      chmod_verified_sync(const char* path, u64 inode,
                                      file_permissions permissions) override;
        long      chown_sync(const char* path, uid_t uid, gid_t gid) override;
        long      chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                      gid_t gid) override;

        private:
        mm::shptr<open_file> open_node(const char* path, u32 flags, u64 inode,
                                       bool verified, long* error);
    };

    class devfs final : public filesystem {
        public:
        constexpr devfs() = default;

        const char* name() const override {
            return "devfs";
        }

        fs::mount* mount(const char* source) const override;

        void attach(devfs_mount* instance) {
            _instance = instance;
        }

        private:
        devfs_mount* _instance = nullptr;
    };
} // namespace astia::fs::filesystems
