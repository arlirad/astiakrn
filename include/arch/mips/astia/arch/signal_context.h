#pragma once

#include <astia/common.hpp>

// Signal context saved across a handler: the syscall image the handler
// returns through, plus the bookkeeping sigreturn validates.
//
// This is a C++/assembly ABI boundary: restore_signal() reinterprets the
// saved bytes as the O32 syscall image, so the leading fields must stay
// offset-identical to syscall_return's layout (pinned in src/arch/mips/
// signal.cpp) and every offset below is part of the interface.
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
        u64 flags; // bit 0: alt stack, bit 1: fault
        u64 fault_epc;
    };

    static_assert(sizeof(mips_signal_context) == 224);
    static_assert(__builtin_offsetof(mips_signal_context, mode) == 0x00);
    static_assert(__builtin_offsetof(mips_signal_context, v0) == 0x08);
    static_assert(__builtin_offsetof(mips_signal_context, v1) == 0x10);
    static_assert(__builtin_offsetof(mips_signal_context, a0) == 0x18);
    static_assert(__builtin_offsetof(mips_signal_context, a1) == 0x20);
    static_assert(__builtin_offsetof(mips_signal_context, a2) == 0x28);
    static_assert(__builtin_offsetof(mips_signal_context, a3) == 0x30);
    static_assert(__builtin_offsetof(mips_signal_context, arg4) == 0x38);
    static_assert(__builtin_offsetof(mips_signal_context, arg5) == 0x40);
    static_assert(__builtin_offsetof(mips_signal_context, epc) == 0x48);
    static_assert(__builtin_offsetof(mips_signal_context, status) == 0x50);
    static_assert(__builtin_offsetof(mips_signal_context, sp) == 0x58);
    static_assert(__builtin_offsetof(mips_signal_context, callee) == 0x60);
    static_assert(__builtin_offsetof(mips_signal_context, fp) == 0xa0);
    static_assert(__builtin_offsetof(mips_signal_context, ra) == 0xa8);
    static_assert(__builtin_offsetof(mips_signal_context, gp) == 0xb0);
    static_assert(__builtin_offsetof(mips_signal_context, hi) == 0xb8);
    static_assert(__builtin_offsetof(mips_signal_context, lo) == 0xc0);
    static_assert(__builtin_offsetof(mips_signal_context, blocked) == 0xc8);
    static_assert(__builtin_offsetof(mips_signal_context, flags) == 0xd0);
    static_assert(__builtin_offsetof(mips_signal_context, fault_epc) == 0xd8);
} // namespace astia::arch
