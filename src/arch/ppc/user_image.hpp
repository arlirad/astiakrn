#pragma once

#include <astia/common.hpp>

// ppc32 user register image.  It mirrors astia::arch::syscall_return's private
// layout word for word (22 words): mode, r3..r8, SRR0, SRR1, r1, r14..r23,
// LR, CR.  The syscall image class owns the ABI; this is the plain copy the
// generic context/signal code stores.
namespace astia::arch::ppc {
    struct user_image {
        u32 mode;
        u32 gpr[6];
        u32 srr0;
        u32 srr1;
        u32 sp;
        u32 callee[10];
        u32 lr;
        u32 cr;
    };

    static_assert(sizeof(user_image) == 22 * sizeof(u32));
} // namespace astia::arch::ppc
