#pragma once

#include <astia/common.hpp>

// Signal context saved across a handler: the syscall image the handler
// returns through, plus the bookkeeping sigreturn validates.
namespace astia::arch {
    struct mips_signal_context {
        u64 mode;
        u64 v0;
        u64 v1;
        u64 a0;
        u64 a1;
        u64 a2;
        u64 a3;
        u64 arg4;
        u64 arg5;
        u64 epc;
        u64 status;
        u64 sp;
        u64 callee[8];
        u64 fp;
        u64 ra;
        u64 gp;
        u64 hi;
        u64 lo;
        u64 blocked;
        u64 flags;     // bit 0: alt stack, bit 1: fault
        u64 fault_epc;
    };
} // namespace astia::arch
