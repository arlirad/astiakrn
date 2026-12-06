#pragma once

#include <astia/common.hpp>

namespace astia::fs::locks {
    /// Advisory record locks, as used by fcntl(F_SETLK/F_GETLK).
    ///
    /// Locks belong to a process and an inode, never to a descriptor: dup
    /// shares them, fork does not inherit them, and closing any descriptor
    /// for the inode drops every lock that process holds on it.
    /// The l_type values mirror the userspace ABI (F_RDLCK/F_WRLCK/F_UNLCK).
    inline constexpr i32 type_read   = 0;
    inline constexpr i32 type_write  = 1;
    inline constexpr i32 type_unlock = 2;

    struct conflict {
        i32 type   = type_unlock;
        u64 start  = 0;
        u64 length = 0;
        u32 pid    = 0;
    };

    /// Set, replace or clear the calling process's lock on the byte range.
    /// A zero length means "to the end of the file".  Returns 0, -EINVAL,
    /// -EAGAIN when another process owns a conflicting range, or -ENOLCK
    /// when the fixed lock table is full.
    long set(u32 device, u64 inode, u32 pid, i32 type, u64 start, u64 length);

    /// Report the first lock owned by another process that would block
    /// `type` over the range; `out.type` is type_unlock when nothing does.
    long get(u32 device, u64 inode, u32 pid, i32 type, u64 start, u64 length,
             conflict& out);

    /// Drop every lock `pid` holds on the inode (close semantics).
    void release_file(u32 device, u64 inode, u32 pid);

    /// Drop every lock the process holds, used when it is torn down.
    void release_process(u32 pid);
} // namespace astia::fs::locks
