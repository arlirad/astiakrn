#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/fs/filesystem.hpp>

namespace astia::fs::filesystems {
    class tmpfs_mount;

    /// A writable view over an immutable lower mount.
    ///
    /// The lower mount (the boot initrd) is consulted for reads; every
    /// mutation lands in an upper tmpfs layer owned by this mount.  Files
    /// that a caller opens for writing are copied up first, so writes never
    /// reach the lower backend.  A name deleted from the lower layer gets a
    /// whiteout entry: the path then looks absent, and re-creating it simply
    /// drops the whiteout and publishes the new upper node.
    ///
    /// The current implementation is deliberately shallow: directories are
    /// copied up on demand as their contents are touched, directory renames
    /// that would need to merge lower children are refused with -EXDEV, and
    /// copy-up is bounded by the tmpfs per-file capacity.
    class overlay_mount final : public mount {
        public:
        /// Take ownership of `upper`; `lower` stays owned by its filesystem
        /// type (the boot initrd instance lives for the kernel's lifetime).
        overlay_mount(fs::mount* lower, tmpfs_mount* upper);
        ~overlay_mount() override;

        overlay_mount(const overlay_mount&)            = delete;
        overlay_mount& operator=(const overlay_mount&) = delete;

        bool read_only() const override {
            return false;
        }

        mm::shptr<open_file> open_sync(const char* path, u32 flags,
                                       long* error = nullptr) override;
        mm::shptr<open_file> open_verified_sync(const char* path, u32 flags, u64 inode,
                                                long* error = nullptr) override;
        mm::shptr<open_file> open_creating_sync(const char* path, u32 flags,
                                                const creation_attributes& attributes,
                                                long* error = nullptr) override;
        mm::shptr<open_file>
             open_creating_verified_sync(const char* path, u32 flags, u64 inode,
                                         const creation_attributes& attributes,
                                         long*                      error = nullptr) override;
        long read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                 file_type* type, u64* inode) override;
        long read_directory_node_sync(u64 inode, u64 index, char* name, u32 capacity,
                                      file_type* type, u64* out_inode) override;
        long mkdir_sync(const char* path, const creation_attributes& attributes) override;
        long mkfifo_sync(const char*                path,
                         const creation_attributes& attributes) override;
        long unlink_sync(const char* path, bool directory) override;
        long unlink_verified_sync(const char* path, bool directory, u64 inode) override;
        long rename_sync(const char* old_path, const char* new_path) override;
        long rename_verified_sync(const char* old_path, const char* new_path,
                                  u64 inode) override;
        long link_sync(const char* old_path, const char* new_path) override;
        long symlink_sync(const char* target, const char* path,
                          const creation_attributes& attributes) override;
        long readlink_sync(const char* path, char* buffer, u32 capacity) const override;

        file_type       node_type_sync(const char* path) const override;
        file_mode       node_mode(const char* path) const override;
        u64             node_inode(const char* path) const override;
        long            node_path(u64 inode, char* buffer, u32 capacity) const override;
        uid_t           node_uid(const char* path) const override;
        gid_t           node_gid(const char* path) const override;
        file_timestamps node_timestamps(const char* path) const override;

        long chmod_sync(const char* path, file_permissions permissions) override;
        long chmod_verified_sync(const char* path, u64 inode,
                                 file_permissions permissions) override;
        long chown_sync(const char* path, uid_t uid, gid_t gid) override;
        long chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                 gid_t gid) override;

        private:
        /// True when the upper layer holds a node at `path`.
        bool upper_has(const char* path) const;
        /// True when a whiteout hides `path` in the lower layer.
        bool whiteouted(const char* path) const;

        /// Record a whiteout for `path`.  Returns false when the table
        /// cannot grow.
        bool whiteout_add(const char* path);
        /// Drop the whiteout for `path`, if any.
        void whiteout_remove(const char* path);

        /// Materialize every ancestor of `path` in the upper layer.
        long ensure_parent(const char* path);
        /// Copy one lower directory into the upper layer, if needed.
        long ensure_directory(const char* dir);
        /// Copy the lower node at `path` into the upper layer.
        long copy_up(const char* path);
        /// Copy a lower regular file's bytes and metadata into the upper layer.
        long copy_up_regular(const char* path, const creation_attributes& attributes);
        /// True when the merged directory `path` has at least one entry.
        bool directory_empty(const char* path);

        fs::mount*   _lower = nullptr;
        tmpfs_mount* _upper = nullptr;

        // Whiteout names are absolute, mount-relative paths.  The table is a
        // simple sorted-free array; a dev session deletes few names.
        char**                 _whiteouts         = nullptr;
        u32                    _whiteout_count    = 0;
        u32                    _whiteout_capacity = 0;
        mutable core::spinlock _whiteout_lock;

        /// One-directory readdir cache: the merged listing is built once and
        /// then served by index.  Every namespace mutation invalidates it.
        struct cached_entry {
            u32       offset = 0;
            u32       length = 0;
            file_type type   = directory_unknown;
            u64       inode  = 0;
        };

        core::spinlock _readdir_lock;
        char           _readdir_path[path_max]{};
        bool           _readdir_valid          = false;
        cached_entry*  _readdir_entries        = nullptr;
        u32            _readdir_count          = 0;
        u32            _readdir_capacity       = 0;
        char*          _readdir_names          = nullptr;
        u32            _readdir_names_used     = 0;
        u32            _readdir_names_capacity = 0;

        void invalidate_readdir();
        long append_readdir_entry(const char* name, file_type type, u64 inode);
        long build_readdir(const char* path);
    };

    class overlay_filesystem final : public filesystem {
        public:
        const char* name() const override {
            return "overlay";
        }

        fs::mount* mount(const char* source) const override;

        bool owns_mount() const override {
            return true;
        }

        void destroy_mount(fs::mount* value) const override;

        /// Bind the immutable layer every later mount() composes over.
        /// Repeated attaches are rejected so the lower cannot change under
        /// live overlay mounts.
        bool attach(fs::mount* lower);

        private:
        fs::mount* _lower = nullptr;
    };

    overlay_filesystem& overlay_type();
} // namespace astia::fs::filesystems
