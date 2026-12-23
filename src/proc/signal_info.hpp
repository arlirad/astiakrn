#pragma once

#include <astia/api/signal.h>
#include <astia/common.hpp>
#include <astia/memory.hpp>

namespace astia::proc {
    /// Build the userspace signal-info record from a zeroed object image so
    /// no uninitialized storage (including any ABI padding) reaches copy_out.
    inline astia_siginfo_t make_siginfo(i32 signo, i32 errno_value, i32 code, i32 pid,
                                        u32 uid, i32 status, u64 addr, u64 value = 0) {
        astia_siginfo_t record;

        fill_zero(&record, sizeof record);

        record.signo           = signo;
        record.errno_value     = errno_value;
        record.code            = code;
        record.pid             = pid;
        record.uid             = uid;
        record.status          = status;
        record.addr            = static_cast<uintptr_t>(addr);
        record.value.sival_ptr = static_cast<uintptr_t>(value);

        return record;
    }
} // namespace astia::proc
