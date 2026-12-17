#pragma once

#include <astia/common.hpp>

// Signal context saved across a handler on MIPS64: the n64 syscall return
// image (first 25 words, see syscall_image.hpp) followed by the bookkeeping
// sigreturn validates.
namespace astia::arch {
    struct mips64_signal_context {
        u64 mode;
        u64 v0, v1;
        u64 a0, a1, a2, a3;
        u64 arg4, arg5;
        u64 epc;
        u64 status;
        u64 sp;
        u64 callee[8];
        u64 fp;
        u64 ra;
        u64 hi;
        u64 lo;
        u64 userlocal;
        u64 blocked;
        u64 flags; // bit 0: alt stack, bit 1: fault
        u64 fault_epc;
    };
} // namespace astia::arch
