#pragma once

#include <astia/api/syscalls.h>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/optional.hpp>

#include "ring.hpp"

namespace astia::io::aio::dispatch {
    /// The caller's current RLIMIT_FSIZE, or infinity when the request has no
    /// owning process (kernel ring).
    inline u64 file_size_limit_for(const proc::process* owner) {
        if (owner == nullptr)
            return ~u64{0};

        astia_rlimit limit{};

        if (owner->get_rlimit(RLIMIT_FSIZE, &limit) < 0)
            return ~u64{0};

        return limit.current;
    }

    mm::shptr<fs::open_file> file_for(proc::process* current, i32 fd);
    mm::shptr<fs::open_file> file_for(i32 fd);
    /// The process that submitted the SQE.  A handler coroutine may resume in
    /// another thread's context (a completion drained by a scheduler yield or a
    /// foreign ready-queue pass), so owner-scoped work must use the slot, not
    /// proc::current_process().  Fixture slots without an owner fall back to
    /// the running process so host tests need not bind one.
    proc::process*   owner_of(const ring::ring_slot& slot);
    long resolve_at_sync(proc::process* current, i32 raw_dirfd, const char* path,
                         char* out, usz capacity, bool follow_final = true);
    core::task<long> resolve_at(proc::process* current, i32 raw_dirfd, const char* path,
                                char* out, usz capacity, bool follow_final = true,
                                core::cltoken token = {});
    long             resolve_path_for(proc::process* current, const char* path, char* out,
                                      usz capacity, bool follow_final);
    bool             parent_writable_sync(proc::process* current, const char* path);
    bool             parent_searchable_sync(proc::process* current, const char* path);
    bool sticky_directory_allows_sync(proc::process* current, const char* path);
    bool directory_listable_sync(proc::process* current, const char* path);
    bool owner_or_writable_sync(proc::process* current, const char* path);
    core::task<bool> parent_writable(proc::process* current, const char* path);
    core::task<bool> parent_searchable(proc::process* current, const char* path);
    core::task<bool> sticky_directory_allows(proc::process* current, const char* path);
    core::task<bool> directory_listable(proc::process* current, const char* path);
    core::task<bool> owner_or_writable(proc::process* current, const char* path);

    /// AIO-side preparation for file-owned I/O: resolve the descriptor,
    /// validate the user vector and pin it into kernel windows.  The handler
    /// then calls open_file::readv/writev itself.
    struct pinned_io {
        mm::shptr<fs::open_file> handle;
        mm::iovec                entries;
        mm::kernel_mapping       mappings[mm::iovec::max_segments];
        fs::buffer               buffers[mm::iovec::max_segments]{};
        u32                      buffered = 0;
        usz                      bytes    = 0;

        pinned_io()                            = default;
        pinned_io(pinned_io&&)                 = default;
        pinned_io& operator=(pinned_io&&)      = default;
        pinned_io(const pinned_io&)            = delete;
        pinned_io& operator=(const pinned_io&) = delete;

        ~pinned_io() {
            entries.release();
        }

        span<const fs::buffer> view() const {
            return span<const fs::buffer>(buffers, buffered);
        }
    };

    optional<pinned_io> prepare_file_io(ring::ring_slot& slot, astia_rings* ring,
                                        const astia_sqe&       sqe,
                                        ::astia::io::direction direction, bool vectored);
    bool                publish_pending(astia_rings* ring, ring::parked_op& op);

    bool dispatch_one(ring::ring_slot& slot, astia_rings* ring, const astia_sqe& sqe);
    void retry_pending(ring::ring_slot& slot, astia_rings* ring);
    void resume_parked(proc::process* owner, astia_rings* ring, ring::parked_op& op,
                       ring::ring_slot* slot = nullptr, u64 generation = 0,
                       ring::parked_op::claim claimed = ring::parked_op::claim::none);
    void complete_control(proc::process* owner, astia_rings* ring, ring::parked_op& op,
                          i32 result, u64 generation = 0,
                          ring::parked_op::claim claimed = ring::parked_op::claim::none);
    u64  poll_now_ns();
} // namespace astia::io::aio::dispatch
