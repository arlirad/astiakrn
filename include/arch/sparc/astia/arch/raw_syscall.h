#pragma once

/* Raw six-argument trap for SPARC V8.  The syscall number travels in %g1 and
 * the arguments in %o0-%o5; the kernel returns the result in %o0.  The trap
 * vector is the port's `ta` entry (0x10). */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long o0 __asm__("o0") = a0;
    register long o1 __asm__("o1") = a1;
    register long o2 __asm__("o2") = a2;
    register long o3 __asm__("o3") = a3;
    register long o4 __asm__("o4") = a4;
    register long o5 __asm__("o5") = a5;
    register long g1 __asm__("g1") = nr;

    __asm__ volatile("ta 0x10"
                     : "+r"(o0)
                     : "r"(o1), "r"(o2), "r"(o3), "r"(o4), "r"(o5), "r"(g1)
                     : "memory", "cc");

    return o0;
}
