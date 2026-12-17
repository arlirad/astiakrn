#pragma once

#include <astia/arch/exception_frame.hpp>

// The generic interrupt contract consumes the same O32 frame the exception
// vector builds.  It is spelled as its own struct (not an alias) because
// <astia/arch/signal.hpp> forward-declares `struct interrupt_frame`; the
// layouts are asserted identical in size below.  `sp` is the interrupted
// context's stack pointer.
namespace astia::arch {
    struct interrupt_frame {
        u32 at;
        u32 v0;
        u32 v1;
        u32 a0;
        u32 a1;
        u32 a2;
        u32 a3;
        u32 t0;
        u32 t1;
        u32 t2;
        u32 t3;
        u32 t4;
        u32 t5;
        u32 t6;
        u32 t7;
        u32 s0;
        u32 s1;
        u32 s2;
        u32 s3;
        u32 s4;
        u32 s5;
        u32 s6;
        u32 s7;
        u32 t8;
        u32 t9;
        u32 lo;
        u32 hi;
        u32 ra;
        u32 fp;
        u32 sp;
        u32 epc;
        u32 cause;
        u32 status;
        u32 badvaddr;
        u32 reserved0;
        u32 reserved1;
    };

    static_assert(sizeof(interrupt_frame) == sizeof(mips::exception_frame));
    static_assert(alignof(interrupt_frame) == alignof(mips::exception_frame));
    static_assert(__builtin_offsetof(interrupt_frame, sp) ==
                  __builtin_offsetof(mips::exception_frame, sp));
    static_assert(__builtin_offsetof(interrupt_frame, epc) ==
                  __builtin_offsetof(mips::exception_frame, epc));

    /// Offer a fault to the process-layer hooks registered through
    /// register_user_fault_handler / register_user_fault_signal_handler.
    /// Returns true when a hook claimed the fault.
    bool offer_user_fault(interrupt_frame* frame);
} // namespace astia::arch
