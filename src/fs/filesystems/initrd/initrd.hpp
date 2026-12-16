#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/span.hpp>

#include <initrd.hpp>

namespace astia::fs::filesystems {
    /// First heap allocation for the entry table; it grows by doubling.
    inline constexpr u32 initrd_initial_entries = 64;

    class initrd_mount final : public mount {
        public:
        ~initrd_mount() override;

        initrd_mount()                               = default;
        initrd_mount(const initrd_mount&)            = delete;
        initrd_mount& operator=(const initrd_mount&) = delete;

        bool attach(const initrd::archive& archive);
        bool add(const char* path, astia::span<const u8> data,
                 file_permissions permissions = readonly_file_permissions);
        bool add_directory(const char*      path,
                           file_permissions permissions = readonly_directory_permissions);

        bool add(const char* path, const void* data, usz size,
                 file_permissions permissions = readonly_file_permissions) {
            return add(path, astia::span<const u8>(static_cast<const u8*>(data), size),
                       permissions);
        }

        bool read_only() const override {
            return true;
        }

        mm::shptr<open_file> open_sync(const char* path, u32 flags,
                                       long* error = nullptr) override;
        long mkdir_sync(const char* path, const creation_attributes& attributes) override;
        long unlink_sync(const char* path, bool directory) override;
        long rename_sync(const char* old_path, const char* new_path) override;
        long link_sync(const char* old_path, const char* new_path) override;
        long symlink_sync(const char* target, const char* path,
                          const creation_attributes& attributes) override;
        long chmod_sync(const char* path, file_permissions permissions) override;
        long chmod_verified_sync(const char* path, u64 inode,
                                 file_permissions permissions) override;
        long chown_sync(const char* path, uid_t uid, gid_t gid) override;
        file_type node_type_sync(const char* path) const override;
        file_mode node_mode(const char* path) const override;
        long read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                 file_type* type, u64* inode) override;

        private:
        struct entry {
            char*                 path        = nullptr; // heap-owned, NUL terminated
            u32                   path_length = 0;
            astia::span<const u8> data;
            file_permissions      permissions;
            file_type             type = file_type::regular;
            /// An earlier archive entry publishes the same child name under
            /// the same parent; readdir skips it.
            bool shadowed = false;
        };

        /// Make room for at least `needed` entries, doubling from
        /// initrd_initial_entries.  The table lives on the heap because a
        /// dev initrd can carry far more than a fixed slot count.
        bool ensure_capacity(u32 needed);

        /// Release every owned path and the table itself.
        void clear();

        const entry* find_entry(const char* path, u32 length) const;
        static u32   path_hash(const char* path, u32 length);
        /// Build the open-addressed path index once the archive is parsed.
        bool build_index();
        bool add_entry(const char* normalized, u32 length, astia::span<const u8> data,
                       file_permissions permissions, file_type type);

        entry* _entries  = nullptr;
        u32    _count    = 0;
        u32    _capacity = 0;
        /// Open-addressed path index; a slot holds an entry index plus one,
        /// zero means empty.  Valid once attach() has finished.
        u32* _index      = nullptr;
        u32  _index_size = 0;
        /// One-directory readdir cache.  The archive is immutable, so the
        /// child list of the last listed directory stays valid and every
        /// index is served without rescanning the table.
        core::spinlock _readdir_lock;
        char           _readdir_path[path_max]{};
        u32            _readdir_path_length = 0;
        bool           _readdir_valid       = false;
        u32*           _readdir_entries     = nullptr;
        u32            _readdir_count       = 0;
        // An attached initrd is immutable for the lifetime of the cached
        // instance.  In particular, attach() must never clear this object
        // while open_file objects can still retain its mount pointer.
        bool _attached = false;
    };

    class initrd_filesystem final : public filesystem {
        public:
        const char* name() const override {
            return "initrd";
        }

        fs::mount* mount(const char* source) const override;
        bool       attach(const initrd::archive& archive);

        private:
        mm::shptr<initrd_mount> _instance;
    };

    initrd_filesystem& initrd_type();
} // namespace astia::fs::filesystems
