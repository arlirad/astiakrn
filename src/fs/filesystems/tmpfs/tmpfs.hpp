#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/mm/phys_region.hpp>

#include "../../../ipc/pipe_buffer.hpp"

namespace astia::fs::filesystems {
    /// Entry table a tmpfs mount starts with, matching the production node
    /// budget.  A mount may ask for more through its "nodes=<count>" source.
    inline constexpr u32 tmpfs_default_entries = max_nodes;
    /// Initial capacity of a tmpfs regular file, as a page count.  Pages are
    /// demand materialised, so this is only the starting address-space
    /// ceiling: a file costs the frames it actually touches plus its
    /// bookkeeping tables.  Start at one page so a package with a thousand
    /// small files does not reserve an 8 MiB table per file.
    inline constexpr usz tmpfs_initial_pages = 1;
    /// Hard ceiling a tmpfs regular file may grow to.  A file starts at
    /// #tmpfs_initial_pages and doubles its lazy region when a write or a
    /// truncate needs more, so small files keep their small bookkeeping
    /// tables while a package archive or a compiler helper can still be
    /// stored.  256 MiB matches the package download limit.
    inline constexpr usz tmpfs_max_pages = 65536;

    class tmpfs_fifo;

    class tmpfs_file : public file,
                       public readable,
                       public writable,
                       public mappable,
                       public truncatable,
                       public syncable {
        public:
        explicit tmpfs_file(usz       pages = tmpfs_initial_pages,
                            file_mode mode  = file_mode(file_type::regular,
                                                        default_file_permissions));
        ~tmpfs_file();

        /// The FIFO contract, engaged only by a named-FIFO node.  Callers
        /// that must open an endpoint reach the pipe through this instead of
        /// knowing the concrete node class.
        virtual optional<tmpfs_fifo&> as_fifo();

        optional<readable&> as_readable() override {
            return *this;
        }

        optional<writable&> as_writable() override {
            return *this;
        }

        optional<mappable&> as_mappable() override {
            return *this;
        }

        optional<truncatable&> as_truncatable() override {
            if (mode().is_directory())
                return {};

            return *this;
        }

        optional<syncable&> as_syncable() override {
            return *this;
        }

        core::task<i64> readv(span<const buffer> buffers, u64 offset, core::cltoken token,
                              bool nonblock) override;
        core::task<i64> writev(span<const buffer> buffers, u64 offset,
                               core::cltoken token, bool nonblock) override;
        core::task<i64> sync(core::cltoken token) override;
        core::task<i64> sync_mapping(mm::phys_region* mapping, u64 offset, u64 length,
                                     u32 flags, core::cltoken token) override;
        long            size() const override;

        u64 inode() const override {
            core::spinlock_guard guard(_lock);
            return _inode;
        }

        u32 nlink() const override {
            core::spinlock_guard guard(_lock);
            return _nlink;
        }

        void add_link() {
            core::spinlock_guard guard(_lock);

            ++_nlink;
        }

        void drop_link() {
            core::spinlock_guard guard(_lock);

            if (_nlink != 0)
                --_nlink;
        }

        file_mode mode() const override {
            core::spinlock_guard guard(_lock);
            return _mode;
        }

        uid_t uid() const override {
            core::spinlock_guard guard(_lock);
            return _uid;
        }

        gid_t gid() const override {
            core::spinlock_guard guard(_lock);
            return _gid;
        }

        long chmod(file_permissions permissions) override {
            core::spinlock_guard guard(_lock);
            _mode = _mode.chmod(permissions);
            advance_times(false, false, true);
            return 0;
        }

        long chown(uid_t owner, gid_t group) override {
            core::spinlock_guard guard(_lock);
            _uid = owner;
            _gid = group;
            advance_times(false, false, true);
            return 0;
        }

        u64 mtime_sec() const override {
            core::spinlock_guard guard(_lock);
            return _times.mtime_sec;
        }

        u64 mtime_nsec() const override {
            core::spinlock_guard guard(_lock);
            return _times.mtime_nsec;
        }

        file_timestamps timestamps() const override {
            core::spinlock_guard guard(_lock);
            return _times;
        }

        long touch(const file_timestamps& times) override;

        long accessed() override {
            core::spinlock_guard guard(_lock);
            advance_times(true, false, false);
            return 0;
        }

        void set_mode(file_mode mode) {
            core::spinlock_guard guard(_lock);

            _mode = mode;

            advance_times(false, false, true);
        }

        mm::phys_region* memory_region() override {
            return _storage;
        }

        core::task<i64> truncate(u64 length, core::cltoken token) override;

        private:
        friend class tmpfs_mount;

        long read_ready(void* buffer, u32 length, u64 offset) override;
        long write_ready(const void* buffer, u32 length, u64 offset) override;
        long truncate_ready(u64 length);
        /// Grow the lazy backing region to at least `needed` pages.  Only a
        /// file with no active mapping can move its storage; a mapped file
        /// that hits the ceiling keeps the old ENOSPC behaviour.
        long grow_locked(usz needed);
        void advance_times(bool atime, bool mtime, bool ctime);

        mm::phys_region* _storage = nullptr;
        u64              _size    = 0;
        file_mode        _mode = file_mode(file_type::regular, default_file_permissions);
        uid_t            _uid{};
        gid_t            _gid{};
        file_timestamps  _times = current_timestamps();
        u64              _inode = 0;
        u32              _nlink = 1;
        // File lock is always acquired after a mount namespace lock.
        mutable core::spinlock _lock;
    };

    /// A named-FIFO node.  Every open endpoint shares this one node, hence
    /// the one pipe buffer: reading an empty FIFO with a writer still open
    /// parks exactly like an anonymous pipe.  Metadata (inode, mode, owner,
    /// links) stays in the tmpfs_file base so a FIFO is a normal directory
    /// entry; the data path is the pipe buffer instead of page storage.
    class tmpfs_fifo final : public tmpfs_file, public pollable {
        public:
        explicit tmpfs_fifo(file_mode mode);

        optional<tmpfs_fifo&> as_fifo() override {
            return *this;
        }

        optional<mappable&> as_mappable() override {
            return {};
        }

        optional<truncatable&> as_truncatable() override {
            return {};
        }

        optional<syncable&> as_syncable() override {
            return {};
        }

        optional<pollable&> as_pollable() override {
            return *this;
        }

        /// Publish the endpoints an open binds; `read`/`write` mirror the
        /// descriptor's access mode so closing it withdraws the same ones.
        void open_endpoint(bool read, bool write) {
            _pipe.open_endpoint(read, write);
        }

        u32  poll(u32 events, u32 flags) override;
        void close(u32 flags) override;
        void duplicate(u32 flags) override;
        long submit(io::request& request) override;
        // A FIFO parks on the pipe, so it keeps the request engine even
        // though its parent file copies in memory.
        core::task<i64> readv(span<const buffer> buffers, u64 offset, core::cltoken token,
                              bool nonblock) override;
        core::task<i64> writev(span<const buffer> buffers, u64 offset,
                               core::cltoken token, bool nonblock) override;

        private:
        long read_ready(void* buffer, u32 length, u64 offset) override;
        long write_ready(const void* buffer, u32 length, u64 offset) override;

        pipe_buffer _pipe;
    };

    class tmpfs_mount final : public mount {
        public:
        tmpfs_mount();
        explicit tmpfs_mount(u32 capacity, bool growable = false);
        ~tmpfs_mount() override;

        /// Whether the mount can hold `requested` nodes.  The inline table
        /// covers the default budget; a larger request needed the chunk
        /// table, so a failed allocation is visible to the filesystem factory.
        bool has_capacity(u32 requested) const {
            return requested <= node_capacity();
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
        long open_shared(const char* path, u32 flags, file_mode mode, uid_t euid,
                         gid_t egid, bool privileged, mm::shptr<open_file>& result);
        long unlink_shared(const char* path, uid_t euid, bool privileged);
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
        long symlink_sync(const char* target, const char* path,
                          const creation_attributes& attributes) override;
        long readlink_sync(const char* path, char* buffer, u32 capacity) const override;

        private:
        file_type node_type_unlocked(const char* path) const;
        long read_directory_locked(const char* path, u64 index, char* name, u32 capacity,
                                   file_type* type, u64* inode);
        /// POSIX readdir marks the listed directory's access time.  Callers
        /// hold _namespace_lock; the node's own lock is taken after it.
        void mark_directory_accessed_locked(const char* path);
        long path_for_inode_locked(u64 inode, char* buffer, u32 capacity) const;
        mm::shptr<open_file> open_node(const char* path, u32 flags, u64 inode,
                                       const creation_attributes* attributes,
                                       long*                      error);
        /// Bind an existing node.  A FIFO publishes a read and/or write
        /// endpoint instead of an ordinary handle, and never truncates.
        mm::shptr<open_file> open_existing(const mm::shptr<tmpfs_file>& node, u32 flags);
        long                 unlink_node(const char* path, bool directory, u64 inode);
        long rename_node(const char* old_path, const char* new_path, u64 inode);

        struct entry {
            bool                  used      = false;
            bool                  directory = false;
            file_mode             mode{};
            char                  path[path_max]{};
            mm::shptr<tmpfs_file> target;
        };

        /// Entries past the inline budget live in fixed-size chunks.  The
        /// table grows one chunk at a time, so it never needs a
        /// multi-megabyte contiguous block from the kernel heap.
        static constexpr u32 chunk_entries = 256;

        struct entry_chunk {
            entry values[chunk_entries];
        };

        entry _inline_entries[tmpfs_default_entries]{};
        // Both fields keep zero-initialised defaults: the kernel runs no
        // global constructors, so a static mount (the shared-memory one) only
        // ever sees the zero image and must still work.
        entry_chunk** _chunks      = nullptr;
        u32           _chunk_count = 0;
        u32           _capacity    = 0;
        /// An explicit "nodes=<count>" budget is fixed; a mount that keeps
        /// the default inline table grows it on demand.  Growth is bounded
        /// only by allocatable memory.
        bool _growable = true;

        /// First free entry, growing the table when the current one is full.
        /// Callers hold _namespace_lock; returns nullptr when the table is
        /// fixed or the growing allocation failed.
        entry* allocate_entry_locked();

        /// Append one chunk to the table.  False when either allocation
        /// fails; the table is then unchanged.
        bool append_chunk();

        entry& at(u32 index) {
            if (index < tmpfs_default_entries)
                return _inline_entries[index];

            const u32 slot = index - tmpfs_default_entries;

            return _chunks[slot / chunk_entries]->values[slot % chunk_entries];
        }

        const entry& at(u32 index) const {
            if (index < tmpfs_default_entries)
                return _inline_entries[index];

            const u32 slot = index - tmpfs_default_entries;

            return _chunks[slot / chunk_entries]->values[slot % chunk_entries];
        }

        u32 node_capacity() const {
            return _capacity != 0 ? _capacity : tmpfs_default_entries;
        }

        // The mount root has no entry; stamp it on first lookup once a clock
        // exists so stat("/tmp") reports a stable creation time.
        mutable file_timestamps _root_times{};
        // rename/link run entirely under _namespace_lock and share this
        // scratch so their 4096-byte working path stays off the kernel stack.
        char _path_scratch[path_max]{};
        // Namespace lock protects entry publication and path identity.
        // Callers may then acquire a file lock, never the reverse.
        mutable core::spinlock _namespace_lock;
    };

    class tmpfs final : public filesystem {
        public:
        const char* name() const override {
            return "tmpfs";
        }

        fs::mount* mount(const char* source) const override;

        bool owns_mount() const override {
            return true;
        }

        void destroy_mount(fs::mount* value) const override {
            delete static_cast<tmpfs_mount*>(value);
        }
    };
} // namespace astia::fs::filesystems
