#include <astia/api/errno.h>

#include "../../proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct setresuid : sys::syscall_handler<setresuid, sys::syscall_id::setresuid,
                                            sys::syscall_mode::sync> {
        static i64 invoke(i64 r, i64 e, i64 s) {
            auto* p = current_process();
            if (!p)
                return -ESRCH;

            if ((r < -1 || static_cast<u64>(r) > ~u32{0}) ||
                (e < -1 || static_cast<u64>(e) > ~u32{0}) ||
                (s < -1 || static_cast<u64>(s) > ~u32{0}))
                return -EINVAL;

            return p->setresuid(static_cast<u32>(r), static_cast<u32>(e),
                                static_cast<u32>(s));
        }
    };
} // namespace astia::proc::syscalls
