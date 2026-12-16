#pragma once

#include <astia/atomic.hpp>
#include <astia/core/task.hpp>
#include <astia/fs.hpp>

#if defined(__clang__)
#define ASTIA_NO_VPTR __attribute__((no_sanitize("vptr")))
#else
#define ASTIA_NO_VPTR
#endif

namespace astia::fs {
    namespace detail {
        /// Mount identity for st_dev.  Registry slots are recycled by
        /// unmount, so the slot index cannot name a mount across time; a
        /// monotonic counter identifies the instance for its whole life.
        u32 allocate_mount_device();
    } // namespace detail

    /// A mounted filesystem instance.  The filesystem type is the
    /// factory; this object carries the mounted state and path lookup.
    class mount {
        public:
        mount() : _device(detail::allocate_mount_device()) {}

        virtual ~mount();

        /// Identity the mount reports as st_dev: nonzero and unique among
        /// live mounts, and shared by every object the mount backs.
        u32 device() const {
            return _device;
        }

        /// True for an immutable mount: create/write namespace operations
        /// must fail with -EROFS instead of silently looking absent.
        virtual bool read_only() const {
            return false;
        }

        /// Open `path`.  A filesystem that cannot satisfy a create reports
        /// why through `error` (for example -ENOSPC for a full node table)
        /// instead of leaving the caller to guess from an empty handle.
        virtual mm::shptr<open_file> open_sync(const char* path, u32 flags,
                                               long* error = nullptr);
        /// Open `path`, binding only the node whose inode is `inode` (zero
        /// when the mount cannot identify one).  Backends that resolve and
        /// open under one namespace lock override this so a name that changed
        /// since the caller checked it fails with -EAGAIN instead of binding
        /// the replacement.
        virtual mm::shptr<open_file> open_verified_sync(const char* path, u32 flags,
                                                        u64 inode, long* error = nullptr);
        /// Open `path`, creating it with `attributes` when it is absent.  A
        /// filesystem with a create path overrides this so the new node is
        /// published with its final metadata instead of a temporary default.
        virtual mm::shptr<open_file>
        open_creating_sync(const char* path, u32 flags,
                           const creation_attributes& attributes, long* error = nullptr);
        /// Verified create: bind the node in `inode` when it already exists,
        /// or publish a new node with `attributes` when the name is absent.
        /// A create-capable backend applies the metadata before publication.
        virtual mm::shptr<open_file>
                     open_creating_verified_sync(const char* path, u32 flags, u64 inode,
                                                 const creation_attributes& attributes,
                                                 long*                      error = nullptr);
        virtual long read_directory_sync(const char* path, u64 index, char* name,
                                         u32 capacity, file_type* type, u64* inode);
        /// Enumerate the directory identified by `inode`, independent of any
        /// name currently referring to it.  Descriptor-based reads use this
        /// so a rename or a recycled pathname cannot switch the object under
        /// an open directory description.  The base implementation resolves
        /// the current name through node_path(); a backend that can walk the
        /// node directly overrides it.
        virtual long read_directory_node_sync(u64 inode, u64 index, char* name,
                                              u32 capacity, file_type* type,
                                              u64* out_inode);
        /// Create a directory at `path` carrying the final permissions and
        /// owner in `attributes`.  A backend applies the metadata before it
        /// publishes the node, so no observer (and no concurrent replacement
        /// of the name) is ever handed the directory's ownership.
        virtual long mkdir_sync(const char* path, const creation_attributes& attributes);
        /// Create a named FIFO at `path` carrying `attributes`.  The filesystem
        /// backs the node with a pipe buffer shared by every open endpoint.
        /// The owner is applied before publication for the same reason as
        /// mkdir().
        virtual long mkfifo_sync(const char* path, const creation_attributes& attributes);
        virtual long unlink_sync(const char* path, bool directory);
        /// Unlink `path` only when the filesystem still reports `inode` for
        /// it.  A backend that resolves and removes under one namespace lock
        /// overrides this so a name that changed since the caller checked it
        /// fails with -EAGAIN instead of removing the replacement.  A zero
        /// inode skips the requirement.
        virtual long unlink_verified_sync(const char* path, bool directory, u64 inode);
        virtual long rename_sync(const char* old_path, const char* new_path);
        /// Rename `old_path` only when the filesystem still reports `inode`
        /// for it.  A backend that resolves and renames under one namespace
        /// lock overrides this so a name that changed since the caller checked
        /// it fails with -EAGAIN instead of moving the replacement.  A zero
        /// inode skips the requirement.
        virtual long      rename_verified_sync(const char* old_path, const char* new_path,
                                               u64 inode);
        virtual long      link_sync(const char* old_path, const char* new_path);
        virtual file_type node_type_sync(const char* path) const;
        virtual file_mode node_mode(const char* path) const;
        virtual u64       node_inode(const char* path) const;
        /// Path of the node identified by `inode` inside this mount, or
        /// -ENOENT when the filesystem has no live name for it.  The result
        /// is mount-relative and always starts with '/'.
        virtual long            node_path(u64 inode, char* buffer, u32 capacity) const;
        virtual uid_t           node_uid(const char* path) const;
        virtual gid_t           node_gid(const char* path) const;
        virtual file_timestamps node_timestamps(const char* path) const;
        virtual long chmod_sync(const char* path, file_permissions permissions);
        /// Change permissions only when `path` still names the node in `inode`
        /// (`0` when the mount cannot identify one).  Backends that resolve and
        /// mutate under one namespace lock override this so a name swapped
        /// since the caller checked it fails with -EAGAIN instead of changing
        /// the replacement.  The default checks node_inode() then calls
        /// chmod(), which is not atomic; ext4 relies on that default.
        virtual long chmod_verified_sync(const char* path, u64 inode,
                                         file_permissions permissions);
        virtual long chown_sync(const char* path, uid_t uid, gid_t gid);
        /// Change ownership only when `path` still names the node in `inode`
        /// (`0` when the mount cannot identify one).  Backends that resolve and
        /// mutate under one namespace lock override this so a name swapped
        /// since the caller checked it fails with -EAGAIN instead of changing
        /// the replacement.
        virtual long chown_verified_sync(const char* path, u64 inode, uid_t uid,
                                         gid_t gid);
        /// Create a symbolic link at `path` pointing at `target`.  `attributes`
        /// is applied to the link node before it is published and describes
        /// the link itself (lchown semantics), never the target.
        virtual long symlink_sync(const char* target, const char* path,
                                  const creation_attributes& attributes);
        virtual long readlink_sync(const char* path, char* buffer, u32 capacity) const;

        /// Coroutine forms appended after every pre-existing virtual: kernel
        /// modules built against older headers keep their vtable slots.  The
        /// base implementations perform the synchronous call inline; a
        /// storage-backed filesystem overrides them and parks the operation.
        /// `token` cancels a parked operation: a backend passes it to its
        /// block I/O, and the base implementations stop before starting.
        ASTIA_NO_VPTR
        virtual core::task<mm::shptr<open_file>> open(const char* path, u32 flags,
                                                      long*         error = nullptr,
                                                      core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<file_type> node_type(const char*   path,
                                                core::cltoken token = {}) const;
        ASTIA_NO_VPTR
        virtual core::task<long> node_info(const char* path, node_metadata& info,
                                           core::cltoken token = {}) const;
        ASTIA_NO_VPTR
        virtual core::task<long> read_symlink(const char* path, char* buffer,
                                              u32           capacity,
                                              core::cltoken token = {}) const;
        ASTIA_NO_VPTR
        virtual core::task<long> read_directory(const char* path, u64 index, char* name,
                                                u32 capacity, file_type* type, u64* inode,
                                                core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> read_directory_node(u64 inode, u64 index, char* name,
                                                     u32 capacity, file_type* type,
                                                     u64*          out_inode,
                                                     core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> mkdir(const char*                path,
                                       const creation_attributes& attributes,
                                       core::cltoken              token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> mkfifo(const char*                path,
                                        const creation_attributes& attributes,
                                        core::cltoken              token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> unlink(const char* path, bool directory,
                                        core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> unlink_verified(const char* path, bool directory,
                                                 u64 inode, core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> symlink(const char* target, const char* path,
                                         const creation_attributes& attributes,
                                         core::cltoken              token = {});
        ASTIA_NO_VPTR
        virtual core::task<mm::shptr<open_file>> open_verified(const char* path,
                                                               u32 flags, u64 inode,
                                                               long* error = nullptr,
                                                               core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<mm::shptr<open_file>>
        open_creating(const char* path, u32 flags, const creation_attributes& attributes,
                      long* error = nullptr, core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<mm::shptr<open_file>>
        open_creating_verified(const char* path, u32 flags, u64 inode,
                               const creation_attributes& attributes,
                               long* error = nullptr, core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> rename(const char* old_path, const char* new_path,
                                        core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> rename_verified(const char* old_path,
                                                 const char* new_path, u64 inode,
                                                 core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> link(const char* old_path, const char* new_path,
                                      core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> chmod(const char* path, file_permissions permissions,
                                       core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> chmod_verified(const char* path, u64 inode,
                                                file_permissions permissions,
                                                core::cltoken    token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> chown(const char* path, uid_t uid, gid_t gid,
                                       core::cltoken token = {});
        ASTIA_NO_VPTR
        virtual core::task<long> chown_verified(const char* path, u64 inode, uid_t uid,
                                                gid_t gid, core::cltoken token = {});

        /// Drive queued device work for callers blocked in the transitional
        /// synchronous adapters.  A memory-backed mount leaves this empty; a
        /// storage-backed mount asks its device to complete parked requests.
        virtual void service_io() {}

        void retain_open() {
            astia::atomic_ref<u32>(_open_count)
                .fetch_add(1u, astia::memory_order::acq_rel);
        }

        void release_open() {
            u32 count =
                astia::atomic_ref<u32>(_open_count).load(astia::memory_order::acquire);

            while (count != 0 && !astia::atomic_ref<u32>(_open_count)
                                      .compare_exchange_strong(
                                          count, count - 1, astia::memory_order::acq_rel,
                                          astia::memory_order::acquire)) {
            }
        }

        u32 open_count() const {
            return astia::atomic_ref<u32>(_open_count).load(astia::memory_order::acquire);
        }

        private:
        const u32   _device;
        mutable u32 _open_count = 0;
    };
} // namespace astia::fs
