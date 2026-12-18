#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "../../proc.hpp"
#include "../../rlimit_policy.hpp"
#include "memory_range.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    namespace {
        /// mlock and munlock share everything but the residency bookkeeping,
        /// and this kernel has none to do: without swap every present page is
        /// already unevictable, so a validated range is the whole operation.
        /// The range is still checked page by page - a hole must fail the
        /// call (ENOMEM, as POSIX specifies) rather than silently succeed -
        /// and mlock honours a finite RLIMIT_MEMLOCK.
        i64 lock_range(u64 addr, i64 len, bool lock) {
            auto* process = current_process();
            if (process == nullptr)
                return -ESRCH;

            span<u8> range;

            if (!user_memory_range(process, addr, len, range))
                return -EINVAL;

            if (lock) {
                astia_rlimit limit{};

                if (process->get_rlimit(RLIMIT_MEMLOCK, &limit) == 0 &&
                    limit.current != rlimit_infinity &&
                    static_cast<u64>(len) > limit.current)
                    return -ENOMEM;
            }

            if (!sys::user_span_ok_for(process, range))
                return -ENOMEM;

            return 0;
        }
    } // namespace

    struct mlock
        : sys::syscall_handler<mlock, sys::syscall_id::mlock, sys::syscall_mode::sync> {
        static i64 invoke(u64 addr, i64 len) {
            return lock_range(addr, len, true);
        }
    };

    struct munlock : sys::syscall_handler<munlock, sys::syscall_id::munlock,
                                          sys::syscall_mode::sync> {
        static i64 invoke(u64 addr, i64 len) {
            return lock_range(addr, len, false);
        }
    };
} // namespace astia::proc::syscalls
