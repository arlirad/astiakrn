#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "../../proc.hpp"
#include "memory_advice.hpp"
#include "memory_range.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct madvise : sys::syscall_handler<madvise, sys::syscall_id::madvise,
                                          sys::syscall_mode::sync> {
        static i64 invoke(u64 addr, i64 len, u32 advice) {
            auto* process = current_process();
            if (process == nullptr)
                return -ESRCH;

            if (!valid_madvise_advice(advice))
                return -EINVAL;

            span<u8> range;

            // Advice applies to whole pages, so the base must name one.
            if (!user_memory_range(process, addr, len, range) ||
                (addr % mm::page_size) != 0)
                return -EINVAL;

            if (!sys::user_span_ok_for(process, range))
                return -ENOMEM;

            // Accepted advice is a hint this kernel can honour by leaving the
            // pages alone: see valid_madvise_advice() in memory_advice.hpp.
            return 0;
        }
    };
} // namespace astia::proc::syscalls
