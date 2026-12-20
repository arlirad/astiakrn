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

    // Word-for-word pins against syscall_return::layout (include/arch/ppc/
    // astia/arch/syscall_image.hpp).  Word 30 is tp and word 39 is the signal
    // mask: a66e880b fixed sigreturn reading the mask as the thread pointer
    // after tp was appended.  b2e38d7a grew the image from 31 to 39 words when
    // r0, r2, r9..r12, XER and CTR became resumable, so both the size and the
    // positions are ABI.  The image order deliberately differs from the
    // vectors.S SYSCALL_* frame order (e.g. CTR is frame word 128 but image
    // word 38); ppc_syscall_entry is the mapping between them.
    static_assert(sizeof(user_image) == astia::arch::syscall_return::bytes);
    static_assert(sizeof(user_image) == 39 * sizeof(u32));
    static_assert(__builtin_offsetof(user_image, mode) == 0); // word 0
    static_assert(__builtin_offsetof(user_image, gpr) == 4);  // words 1..6
    static_assert(__builtin_offsetof(user_image, gpr[5]) == 24);
    static_assert(__builtin_offsetof(user_image, srr0) == 28);   // word 7
    static_assert(__builtin_offsetof(user_image, srr1) == 32);   // word 8
    static_assert(__builtin_offsetof(user_image, sp) == 36);     // word 9
    static_assert(__builtin_offsetof(user_image, callee) == 40); // words 10..27
    static_assert(__builtin_offsetof(user_image, callee[17]) == 108);
    static_assert(__builtin_offsetof(user_image, lr) == 112);     // word 28
    static_assert(__builtin_offsetof(user_image, cr) == 116);     // word 29
    static_assert(__builtin_offsetof(user_image, tp) == 120);     // word 30
    static_assert(__builtin_offsetof(user_image, resume) == 124); // word 31
    static_assert(__builtin_offsetof(user_image, resume.r0) == 124);
    static_assert(__builtin_offsetof(user_image, resume.r2) == 128);
    static_assert(__builtin_offsetof(user_image, resume.r9) == 132);
    static_assert(__builtin_offsetof(user_image, resume.r10) == 136);
    static_assert(__builtin_offsetof(user_image, resume.r11) == 140);
    static_assert(__builtin_offsetof(user_image, resume.r12) == 144);
    static_assert(__builtin_offsetof(user_image, resume.xer) == 148);
    static_assert(__builtin_offsetof(user_image, resume.ctr) == 152); // word 38
    static_assert(__builtin_offsetof(user_image, resume) +
                      sizeof(astia::arch::resume_registers) ==
                  astia::arch::syscall_return::bytes);
} // namespace astia::arch::ppc
