#pragma once

#include <astia/arch/syscall_image.hpp>
#include <astia/common.hpp>

// ppc32 user register image.  It mirrors astia::arch::syscall_return's private
// layout word for word (39 words): mode, r3..r8, SRR0/SRR1, r1, r14..r31,
// LR, CR, r13 (thread pointer), then r0, r2, r9..r12, XER and CTR.  The
// syscall image class owns the ABI; this is the plain copy the generic
// context/signal code stores.
namespace astia::arch::ppc {
    struct user_image {
        u32                           mode;
        u32                           gpr[6];
        u32                           srr0;
        u32                           srr1;
        u32                           sp;
        u32                           callee[18];
        u32                           lr;
        u32                           cr;
        u32                           tp; ///< r13, the ppc32 thread pointer.
        astia::arch::resume_registers resume;
    };

    static_assert(sizeof(user_image) == astia::arch::syscall_return::bytes);
} // namespace astia::arch::ppc
