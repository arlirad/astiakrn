#pragma once

/* Raw six-argument trap: the ppc32 EABI syscall convention is r0 = number,
 * r3..r8 = arguments, result in r3.
 *
 * The kernel entry preserves r3..r8, r14..r31, r13, LR, CR and the stack, but
 * its C handlers are free to use r9..r12, XER and CTR, so those are clobbers:
 * a value the compiler keeps live across the trap in one of them would not
 * survive.  r0 and r3 are in-out so the compiler re-materializes the number
 * before every trap instead of caching it in a clobbered register.
 *
 * This is the contract the trap return must keep (astiakrn#865): the
 * argument window and the callee-saved registers come back from the frame,
 * and only the declared scratch (r9-r12, XER, CTR, CR0) is exposed to the C
 * handlers. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = a0;
    register long r4 __asm__("r4") = a1;
    register long r5 __asm__("r5") = a2;
    register long r6 __asm__("r6") = a3;
    register long r7 __asm__("r7") = a4;
    register long r8 __asm__("r8") = a5;

    __asm__ volatile("sc"
                     : "+r"(r3), "+r"(r0)
                     : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8)
                     : "memory", "cr0", "r9", "r10", "r11", "r12", "xer", "ctr");

    return r3;
}
