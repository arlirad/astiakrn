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
        u64 at;
        u64 t0;
        u64 t1;
        u64 t2;
        u64 t3;
        u64 t4;
        u64 t5;
        u64 t6;
        u64 t7;
        u64 t8;
        u64 t9;
        u64 blocked;
        u64 flags; // bit 0: alt stack, bit 1: fault
        u64 fault_epc;
    };

    static_assert(sizeof(mips_signal_context) == 312);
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
    static_assert(__builtin_offsetof(mips_signal_context, at) == 0xc8);
    static_assert(__builtin_offsetof(mips_signal_context, t0) == 0xd0);
    static_assert(__builtin_offsetof(mips_signal_context, t1) == 0xd8);
    static_assert(__builtin_offsetof(mips_signal_context, t2) == 0xe0);
    static_assert(__builtin_offsetof(mips_signal_context, t3) == 0xe8);
    static_assert(__builtin_offsetof(mips_signal_context, t4) == 0xf0);
    static_assert(__builtin_offsetof(mips_signal_context, t5) == 0xf8);
    static_assert(__builtin_offsetof(mips_signal_context, t6) == 0x100);
    static_assert(__builtin_offsetof(mips_signal_context, t7) == 0x108);
    static_assert(__builtin_offsetof(mips_signal_context, t8) == 0x110);
    static_assert(__builtin_offsetof(mips_signal_context, t9) == 0x118);
    static_assert(__builtin_offsetof(mips_signal_context, blocked) == 0x120);
    static_assert(__builtin_offsetof(mips_signal_context, flags) == 0x128);
    static_assert(__builtin_offsetof(mips_signal_context, fault_epc) == 0x130);
} // namespace astia::arch
