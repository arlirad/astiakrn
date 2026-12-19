#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "../../proc.hpp"
#include "../../rlimit_policy.hpp"
#include "memory_advice.hpp"
#include "memory_range.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    namespace {
        /// mlock and munlock share everything but the residency bookkeeping,
        /// and this kernel has none to do: without swap every present page is
        /// already unevictable, so a validated range is the whole operation.
        /// Linux rounds the range to pages, so the helpers in
        /// memory_advice.hpp produce the same span the kernel would.
        /// The range is still checked page by page - a hole must fail the
        /// call (ENOMEM, as POSIX specifies) rather than silently succeed -
        /// and mlock honours a finite RLIMIT_MEMLOCK.  munlock never requires
        /// the pages to be locked (there is no lock state to consult) and
        /// never charges the limit: it only validates the range.
        i64 lock_range(u64 addr, i64 len, bool lock) {
            auto* process = current_process();
            if (process == nullptr)
                return -ESRCH;

            u64 first = 0;
            u64 last  = 0;

            if (!mlock_range(addr, len, first, last))
                return -EINVAL;

            // A page-aligned zero length names no pages: Linux returns 0
            // without validating or charging anything.
            if (first == last)
                return 0;

            span<u8> range;

            i64 length = 0;

            // The rounded span is u64: reject one the i64 range interface
            // cannot represent before casting (see advice_span_length()).
            if (!advice_span_length(first, last, length) ||
                !user_memory_range(process, first, length, range))
                return -EINVAL;

            if (lock) {
                astia_rlimit limit{};

                if (process->get_rlimit(RLIMIT_MEMLOCK, &limit) == 0 &&
                    limit.current != rlimit_infinity && last - first > limit.current)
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
