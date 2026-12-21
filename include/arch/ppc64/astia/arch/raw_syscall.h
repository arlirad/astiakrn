#pragma once

/* Raw six-argument trap.  The ppc64 syscall convention is r0 = number,
 * r3..r8 = arguments, r3 = return value.
 *
 * r0 and r3 are in-out: the entry consumes r0 as the syscall number and its
 * rfid epilogue leaves SRR1 in r0, so the register does not survive the trap.
 * Marking it written keeps the compiler from caching a live value there
 * across the trap. */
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
                     // The entry path uses r11/r12 as scratch before saving
                     // them, and ELFv2 makes r9-r12 volatile: list all four so
                     // a caller value cannot silently survive as clobbered.
                     : "memory", "cr0", "r9", "r10", "r11", "r12", "xer", "ctr");

    return r3;
}
