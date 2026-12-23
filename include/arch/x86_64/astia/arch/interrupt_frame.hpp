#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// The register/iret image the x86-64 ISR stubs push.  The asm owns the
    /// layout; this definition is port-private so generic code only sees an
    /// opaque frame handle.
    ///
    /// A privilege-change exception also pushes the interrupted SS:RSP, so
    /// `rsp`/`ss` are only valid when `cs` has RPL 3.
    struct interrupt_frame {
        u64 r15, r14, r13, r12, r11, r10, r9, r8;
        u64 rdi, rsi, rbp, rbx, rdx, rcx, rax;
        u64 vector, error;
        u64 rip, cs, rflags, rsp, ss;
    };

    // isrs.S owns the layout: isr_common pushes the GPRs in the order below
    // (r15 last pushed, at the lowest address), the generated stub has already
    // pushed [vector][error], and the CPU pushed the iret frame (rip, cs,
    // rflags and - on a ring transition - rsp, ss).  The ring-3 entry path
    // hand-builds the same order, so a drift here resumes user code with the
    // wrong register.
    static_assert(sizeof(interrupt_frame) == 22 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, r15) == 0 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, r8) == 7 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, rdi) == 8 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, rax) == 14 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, vector) == 15 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, error) == 16 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, rip) == 17 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, cs) == 18 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, rflags) == 19 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, rsp) == 20 * sizeof(u64));
    static_assert(__builtin_offsetof(interrupt_frame, ss) == 21 * sizeof(u64));
} // namespace astia::arch
