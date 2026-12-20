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

            u64 first = 0;
            u64 last  = 0;

            // Linux validates the advice and the page-aligned start first,
            // then treats a zero length as a successful no-op without
            // consulting the mapping.
            if (!madvise_range(addr, len, first, last))
                return -EINVAL;

            if (first == last)
                return 0;

            span<u8> range;

            i64 length = 0;

            // The rounded span is u64: reject one the i64 range interface
            // cannot represent before casting (see advice_span_length()).
            if (!advice_span_length(first, last, length) ||
                !user_memory_range(process, first, length, range))
                return -EINVAL;

            if (!sys::user_span_ok_for(process, range))
                return -ENOMEM;

            // Accepted advice is a hint this kernel honours by leaving the
            // pages alone.  MADV_DONTNEED cannot be destructive here: the
            // next touch of a discarded page would have to be repopulated,
            // and the fault path only repairs write faults on private
            // mappings (see valid_madvise_advice() in memory_advice.hpp).
            return 0;
        }
    };
} // namespace astia::proc::syscalls
