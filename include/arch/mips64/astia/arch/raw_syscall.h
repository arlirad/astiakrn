#pragma once

/* Raw six-argument trap for N64: the syscall number goes in $v0 and the
 * arguments in $a0-$a3 plus $a4/$a5.  Under the N64 ABI $8/$9 are the a4/a5
 * argument registers (the O32 assembler calls the same registers $t0/$t1),
 * so all six arguments stay in registers - there are no stack argument slots
 * as in O32.
 *
 * The MIPS64 bring-up does not enter user mode yet; this is the userspace ABI
 * header the libc will use once user entry lands. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long v0 __asm__("$2") = nr;
    register long r4 __asm__("$4") = a0;
    register long r5 __asm__("$5") = a1;
    register long r6 __asm__("$6") = a2;
    register long r7 __asm__("$7") = a3;
    register long r8 __asm__("$8") = a4;
    register long r9 __asm__("$9") = a5;

    __asm__ volatile("syscall"
                     : "+r"(v0)
                     : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8), "r"(r9)
                     : "memory");

    return v0;
}
