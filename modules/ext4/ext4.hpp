#include <astia/core/sem.hpp>
#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/fs/open_file.hpp>
#include <astia/mm/share.hpp>
#include <astia/mm/shptr.hpp>

#include "dir.hpp"
#include "disk.hpp"
#include "extent.hpp"
#include "journal.hpp"
#include "space.hpp"

namespace astia::ext4 {
    class mount;

    class file final : public fs::file,
                       public fs::readable,
                       public fs::writable,
                       public fs::truncatable,
                       public fs::syncable {
        public:
        file(mount* owner, const inode_record& node) : _owner(owner), _node(node) {}

        ~file() override;

        /// Create a file object while holding the mount lock, taking one open
        /// reference for its inode; the destructor drops it.
        static mm::shptr<file> create(mount* owner, const inode_record& node);

        optional<fs::readable&> as_readable() override {
            return *this;
        }

        optional<fs::writable&> as_writable() override {
            return *this;
        }

        optional<fs::truncatable&> as_truncatable() override {
            return *this;
        }

        optional<fs::syncable&> as_syncable() override {
            return *this;
        }

        core::task<i64> readv(span<const fs::buffer> buffers, u64 offset,
                              core::cltoken token, bool nonblock) override;
        core::task<i64> writev(span<const fs::buffer> buffers, u64 offset,
                               core::cltoken token, bool nonblock) override;
        long            size() const override;
        fs::file_mode   mode() const override;

        uid_t uid() const override {
            return uid_t(_node.uid());
        }

        gid_t gid() const override {
            return gid_t(_node.gid());
        }

        u64 inode() const override {
            return _node.number;
        }

        u32 nlink() const override {
            return _node.links_count();
        }

        core::task<i64>     truncate(u64 length, core::cltoken token) override;
        long                truncate_sync(u64 length) override;
        core::task<i64>     sync(core::cltoken token) override;
        long                chmod(fs::file_permissions permissions) override;
        long                chown(uid_t uid, gid_t gid) override;
        long                touch(const fs::file_timestamps& times) override;
        core::task<long>    chmod_async(fs::file_permissions permissions) override;
        core::task<long>    chown_async(uid_t uid, gid_t gid) override;
        core::task<long>    touch_async(const fs::file_timestamps& times) override;
        fs::file_timestamps timestamps() const override;
        u64                 mtime_sec() const override;
        u64                 mtime_nsec() const override;

        private:
        long read_ready(void* buffer, u32 length, u64 offset) override;
        long write_ready(const void* buffer, u32 length, u64 offset) override;

        mount*       _owner;
        inode_record _node;
    };

    class mount final : public fs::mount {
        public:
        explicit mount(const char* source);
        ~mount() override;

        bool             initialize();
        core::task<bool> initialize_async();
        core::task<long> read_directory(const char* path, u64 index, char* name,
                                        u32 capacity, fs::file_type* type, u64* inode,
                                        core::cltoken token = {}) override;
        core::task<long> read_directory_node(u64 inode, u64 index, char* name,
                                             u32 capacity, fs::file_type* type,
                                             u64*          out_inode,
                                             core::cltoken token = {}) override;
        fs::file_mode    node_mode(const char* path) const override;
        u64              node_inode(const char* path) const override;
        long             node_path(u64 inode, char* buffer, u32 capacity) const override;
        uid_t            node_uid(const char* path) const override;
        gid_t            node_gid(const char* path) const override;
        fs::file_timestamps       node_timestamps(const char* path) const override;
        core::task<fs::file_type> node_type(const char*   path,
                                            core::cltoken token = {}) const override;
        core::task<long>          node_info(const char* path, fs::node_metadata& info,
                                            core::cltoken token = {}) const override;
        core::task<long> read_symlink(const char* path, char* buffer, u32 capacity,
                                      core::cltoken token = {}) const override;

        bool read_only() const override {
            return !_writable;
        }

        void service_io() override;

        bool sync();
        u32  block_size() const;

#if defined(ASTIA_EXT4_TEST_HOOKS)
        static bool test_set_quota_reconcile_failure(bool enabled);
#endif

        core::task<long> mkdir(const char*                    path,
                               const fs::creation_attributes& attributes,
                               core::cltoken                  token = {}) override;
        core::task<long> symlink(const char* target, const char* path,
                                 const fs::creation_attributes& attributes,
                                 core::cltoken                  token = {}) override;
        core::task<long> link(const char* old_path, const char* new_path,
                              core::cltoken token = {}) override;
        core::task<long> chmod(const char* path, fs::file_permissions permissions,
                               core::cltoken token = {}) override;
        core::task<long> chown(const char* path, uid_t uid, gid_t gid,
                               core::cltoken token = {}) override;
        core::task<long> unlink(const char* path, bool directory,
                                core::cltoken token = {}) override;
        core::task<long> unlink_verified(const char* path, bool directory, u64 inode,
                                         core::cltoken token = {}) override;
        core::task<long> rename(const char* old_path, const char* new_path,
                                core::cltoken token = {}) override;
        core::task<long> rename_verified(const char* old_path, const char* new_path,
                                         u64 inode, core::cltoken token = {}) override;
        core::task<long> chmod_verified(const char* path, u64 inode,
                                        fs::file_permissions permissions,
                                        core::cltoken        token = {}) override;
        core::task<long> chown_verified(const char* path, u64 inode, uid_t uid, gid_t gid,
                                        core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>> open(const char* path, u32 flags,
                                                  long*         error = nullptr,
                                                  core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_verified(const char* path, u32 flags, u64 inode, long* error = nullptr,
                      core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_creating(const char* path, u32 flags,
                      const fs::creation_attributes& attributes, long* error = nullptr,
                      core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_creating_verified(const char* path, u32 flags, u64 inode,
                               const fs::creation_attributes& attributes,
                               long* error = nullptr, core::cltoken token = {}) override;

        long read_file(const inode_record& node, void* buffer, u32 length, u64 offset);
        long write_file(inode_record& node, const void* buffer, u32 length, u64 offset);
        /// Coroutine data path.  The mount spinlock is only held for short
        /// metadata pieces (extent mapping/allocation, inode mutation) and is
        /// always released before awaiting device I/O.
        ///
        /// Lock/pump invariant: metadata volume calls drive their coroutine
        /// through `run_io`, which services this mount's source device_file
        /// queue.  The requests submitted by that `run_io` belong to the
        /// volume coroutine task, which has no mount-level continuation, so
        /// the pump only advances volume work and metadata I/O stays
        /// serialised under `_lock`.  File-data requests are awaited with
        /// `_lock` released.
        core::task<i64>  read_file_async(const inode_record& node, void* buffer,
                                         u32 length, u64 offset, core::cltoken token);
        core::task<i64>  write_file_async(inode_record& node, const void* buffer,
                                          u32 length, u64 offset, core::cltoken token);
        core::task<long> truncate_file_async(inode_record& node, u64 size,
                                             core::cltoken token);
        long             truncate_file(inode_record& node, u64 size);
        long             chmod_node(inode_record& node, fs::file_permissions permissions);
        long             chown_node(inode_record& node, uid_t uid, gid_t gid);
        long             touch_node(inode_record& node, const fs::file_timestamps& times);

        private:
        friend class file;

        long finish(long result);
        long reconcile_quota();

        static core::task<i64> source_read(void* context, void* buffer, u32 length,
                                           u64 offset, core::cltoken token);
        static core::task<i64> source_write(void* context, const void* buffer, u32 length,
                                            u64 offset, core::cltoken token);
        static core::task<i64> source_read_batch(void* context, const io_scatter* entries,
                                                 u32 count, core::cltoken token);
        static core::task<i64> source_write_batch(void*             context,
                                                  const io_scatter* entries, u32 count,
                                                  core::cltoken token);
        static void            source_service(void* context);

        static bool      split_parent(const char* path, char* parent, u32 parent_capacity,
                                      char* name, u32 name_capacity);
        bool             lookup(const char* path, inode_record& node) const;
        core::task<bool> lookup_async(const char* path, inode_record& node,
                                      core::cltoken token) const;
        core::task<long> read_directory_at_async(const inode_record& node, u64 index,
                                                 char* name, u32 capacity,
                                                 fs::file_type* type, u64* inode,
                                                 core::cltoken token);
        core::task<long> finish_async(long result);
        core::task<long> resolve_parent_async(const char* path, inode_record& parent,
                                              char          name[256],
                                              core::cltoken token = {}) const;
        core::task<long> deinline_async(inode_record& node);
        core::task<long> do_chmod_node_async(inode_record&        node,
                                             fs::file_permissions permissions);
        core::task<long> do_chown_node_async(inode_record& node, uid_t uid, gid_t gid);
        core::task<long> chmod_node_async(inode_record&        node,
                                          fs::file_permissions permissions);
        core::task<long> chown_node_async(inode_record& node, uid_t uid, gid_t gid);
        core::task<long> touch_node_async(inode_record&              node,
                                          const fs::file_timestamps& times);
        core::task<long> do_truncate_file_async(inode_record& node, u64 size,
                                                core::cltoken token);
        core::task<bool> reload_inode_async(inode_record& node,
                                            core::cltoken token) const;
        core::task<bool> refresh_inode_async(inode_record& node,
                                             core::cltoken token) const;
        core::task<mm::shptr<fs::open_file>>
        open_impl(const char* path, u32 flags, u64 expected, bool verified,
                  const fs::creation_attributes* attributes, long* error,
                  core::cltoken token);
        core::task<long> unlink_impl(const char* path, bool directory, u64 expected,
                                     bool verified, core::cltoken token);
        core::task<long> rename_impl(const char* old_path, const char* new_path,
                                     u64 expected, bool verified, core::cltoken token);
        core::task<bool> descends_from_async(const inode_record& ancestor,
                                             const inode_record& node,
                                             core::cltoken       token) const;
        core::task<bool> orphan_add_async(inode_record& node, core::cltoken token);
        core::task<bool> orphan_remove_async(inode_record& node, core::cltoken token);
        core::task<long> release_node_async(inode_record& parent, inode_record& node,
                                            core::cltoken token);
        core::task<long> remove_entry_async(inode_record& parent, const char* name,
                                            inode_record& node, core::cltoken token);
        core::task<long> rewrite_parent_entry_async(inode_record& directory_node,
                                                    u32 parent, core::cltoken token);

        long do_read_file(const inode_record& node, void* buffer, u32 length,
                          u64 offset) const;
        long read_inline(const inode_record& node, void* buffer, u32 count,
                         u64 offset) const;
        long deinline(inode_record& node);
        long do_write_file(inode_record& node, const void* buffer, u32 length,
                           u64 offset);
        long do_truncate_file(inode_record& node, u64 size);
        bool refuses_verity_write(const inode_record& node) const;
        long do_chmod_node(inode_record& node, fs::file_permissions permissions);
        long do_chown_node(inode_record& node, uid_t uid, gid_t gid);
        long do_touch_node(inode_record& node, const fs::file_timestamps& times);
        bool refresh_inode(inode_record& node);
        bool reload_inode(inode_record& node);
        u64  inode_size(u32 number) const;

        static constexpr u32 open_reference_capacity = 64;

        struct open_reference {
            u32 inode = 0;
            u16 count = 0;
        };

        bool acquire_inode(u32 inode);
        bool release_inode(u32 inode, bool& changed);
        void release_inode_reference(u32 inode);
        u16  open_count_for(u32 inode) const;

        bool cleanup_orphan_inode(inode_record& node);
        bool cleanup_orphan_file();
        bool process_orphans();
        bool orphan_add(inode_record& node);
        bool orphan_remove(inode_record& node);

        static fs::file_type       vfs_type(ext4::node_type_sync type);
        static fs::file_mode       vfs_mode(const inode_record& node);
        static fs::file_timestamps timestamps_of(const inode_record& node);

        char _source_path[fs::path_max]{};

        mm::shptr<fs::open_file> _source;
        mutable volume           _volume;
        space                    _space{_volume};
        journal                  _journal;
        open_reference           _open_refs[open_reference_capacity]{};
        core::mutex              _mutation_lock;

        mutable core::spinlock _lock;
        bool                   _writable = false;
    };

    class filesystem final : public fs::filesystem {
        public:
        const char* name() const override {
            return "ext4";
        }

        fs::mount*             mount(const char* source) const override;
        core::task<fs::mount*> mount_async(const char* source) const override;

        bool owns_mount() const override {
            return true;
        }

        void destroy_mount(fs::mount* value) const override {
            delete static_cast<ext4::mount*>(value);
        }
    };

    filesystem& type();

    bool register_filesystem();
    void unregister_filesystem();
} // namespace astia::ext4
