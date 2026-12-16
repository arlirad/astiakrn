#pragma once

/* Raw six-argument trap for O32: the syscall number goes in $v0, the first
 * four arguments in $a0-$a3, and the remaining two in the caller's stack
 * argument slots.  The kernel returns the result in $v0.
 *
 * M1 does not enter user mode yet; this is the userspace ABI header the libc
 * will use once EL0-style entry lands (M2b). */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long v0 __asm__("$2") = nr;
    register long r4 __asm__("$4") = a0;
    register long r5 __asm__("$5") = a1;
    register long r6 __asm__("$6") = a2;
    register long r7 __asm__("$7") = a3;
    long          stack_args[2]    = {a4, a5};

    __asm__ volatile("syscall"
                     : "+r"(v0)
                     : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "m"(stack_args)
                     : "memory");

    return v0;
}
