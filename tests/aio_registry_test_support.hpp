#pragma once

#include <astia/api/aio.h>
#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/fs.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::io::aio::ring {
    struct ring_slot;
}

namespace astia::io::aio::test_support {
    struct touch_record {
        char                path[128]{};
        fs::file_timestamps times{};
        bool                follow_final = true;
    };

    struct cq_capture {
        astia_rings           ring{};
        mutable astia_cq_ring cq{};
        astia_cqe             cqes[64]{};

        cq_capture();

        u32              count() const;
        const astia_cqe* at(u32 index) const;
        i32              result(u32 index) const;
        u64              user_data(u32 index) const;
        void             consume(u32 count);
    };

    struct chown_record {
        bool  called = false;
        uid_t uid{};
        gid_t gid{};
        bool  follow_final = true;
    };

    struct chmod_record {
        bool                 called = false;
        char                 path[fs::path_max]{};
        fs::file_permissions permissions{};
    };

    struct creation_record {
        bool                    called = false;
        char                    path[fs::path_max]{};
        fs::creation_attributes attributes{};
    };

    struct mkdir_record {
        bool                    called = false;
        char                    path[fs::path_max]{};
        fs::creation_attributes attributes{};
    };

    using mkfifo_record = mkdir_record;

    struct symlink_record {
        char                    target[fs::path_max]{};
        char                    path[fs::path_max]{};
        fs::creation_attributes attributes{};
        bool                    called = false;
    };

    struct remove_record {
        bool called = false;
        char path[fs::path_max]{};
        bool directory = false;
    };

    struct link_record {
        bool called = false;
        char old_path[fs::path_max]{};
        char new_path[fs::path_max]{};
        bool follow_old = false;
    };

    struct rename_record {
        bool called = false;
        char old_path[fs::path_max]{};
        char new_path[fs::path_max]{};
    };

    void reset_environment();
    void install_current_process();
    void clear_current_process();
    void bind_slot_owner(ring::ring_slot& slot);
    void expect_memory_owner_from_current();
    void clear_expected_memory_owner();

    u32                    open_path_calls();
    const chown_record&    last_chown_path();
    const chmod_record&    last_chmod_path();
    const creation_record& last_creation();
    const mkdir_record&    last_mkdir();
    const mkfifo_record&   last_mkfifo();
    const symlink_record&  last_symlink();
    const remove_record&   last_remove_path();
    const link_record&     last_link();
    const rename_record&   last_rename_path();
    bool                   last_resolve_follow_final();
    void                   set_readlink_target(const char* target);

    i32  install_descriptor(const mm::shptr<fs::open_file>& file, u32 flags = 0);
    bool descriptor_present(i32 fd);
    u32  descriptor_flags(i32 fd);
    u32  descriptor_count();
    void clear_descriptor(i32 fd);
    void set_copy_out_fault(const void* address, usz length);
    void clear_copy_out_fault();

    void set_open_file(const mm::shptr<fs::open_file>& file);
    void set_open_error(long error);
    void set_read_only(bool read_only);
    void set_resolve_error(long error);
    void set_pipe_files(const mm::shptr<fs::open_file>& read_end,
                        const mm::shptr<fs::open_file>& write_end);
    void set_socket_file(const mm::shptr<fs::open_file>& file);
    void set_socketpair_files(const mm::shptr<fs::open_file>& first,
                              const mm::shptr<fs::open_file>& second);
    void set_node_mode(fs::file_mode mode);
    void set_node_mode(const char* path, fs::file_mode mode);
    void set_node_owner(const char* path, uid_t uid, gid_t gid);
    void set_node_identity(const char* path, u32 device, u64 inode);
    void set_directory_entry_inode(u64 inode);
    void set_process_credentials(uid_t uid, gid_t gid);
    void set_process_umask(u32 mask);
    void set_process_root(const char* root);
    void set_process_cwd(const char* cwd);
    void set_memory_allowed(bool allowed);
    void set_memory_writable(bool allowed);
    void set_timer(u64 hz, u64 ticks);
    void add_timer_ticks(u64 ticks);
    void release_parked(ring::ring_slot& slot);

    /// How many device-ready notifications reached the AIO layer (the host
    /// stubs for io_device_ready_context count them).
    u32  device_ready_count();
    u32  device_ready_count(const fs::file* device);
    void set_defer_resumes(bool defer);
    u32  drain_deferred_resumes();

    /// Park the next fs::node_info() on `gate`, then run to completion.
    void set_node_info_gate(astia::core::completion<long>* gate);
    void clear_node_info_gate();
    /// Whether the node_info entry point saw a cancelled token.
    bool node_info_token_was_canceled();

    bool                touch_called();
    const touch_record& last_touch();
    void                clear_touch_record();
} // namespace astia::io::aio::test_support
