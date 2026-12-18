#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "../../proc.hpp"
#include "memory_advice.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct mlockall : sys::syscall_handler<mlockall, sys::syscall_id::mlockall,
                                           sys::syscall_mode::sync> {
        static i64 invoke(u32 flags) {
            if (current_process() == nullptr)
                return -ESRCH;

            if (!valid_mlockall_flags(flags))
                return -EINVAL;

            // No swap: every mapping is already resident as far as eviction
            // is concerned, so CURRENT and FUTURE have nothing left to do.
            // MCL_ONFAULT is accepted as the weaker form of the same lock.
            return 0;
        }
    };

    struct munlockall : sys::syscall_handler<munlockall, sys::syscall_id::munlockall,
                                             sys::syscall_mode::sync> {
        static i64 invoke() {
            if (current_process() == nullptr)
                return -ESRCH;

            return 0;
        }
    };
} // namespace astia::proc::syscalls
