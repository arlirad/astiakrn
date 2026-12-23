#pragma once

/* Raw six-argument trap for SPARC V9: %g1 carries the trap number, the
 * arguments are %o0..%o5 and the result comes back in %o0.  0x6d is the
 * sun4u software-trap vector the syscall entry will own (TT 0x16d). */
#if defined(__sparc__)
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long g1 __asm__("g1") = nr;
    register long o0 __asm__("o0") = a0;
    register long o1 __asm__("o1") = a1;
    register long o2 __asm__("o2") = a2;
    register long o3 __asm__("o3") = a3;
    register long o4 __asm__("o4") = a4;
    register long o5 __asm__("o5") = a5;

    __asm__ volatile("ta 0x6d"
                     : "+r"(o0)
                     : "r"(g1), "r"(o1), "r"(o2), "r"(o3), "r"(o4), "r"(o5)
                     : "memory");

    return o0;
}
#else
/* The host build compiles shared kernel TUs which include this header for
 * the public API, but the SPARC register constraints exist only on a SPARC
 * target.  Nothing calls the trap on the host, so the stub only has to
 * compile.  __sparc__ is a target macro, so a cross build for SPARC still
 * gets the real trap above. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    (void) nr;
    (void) a0;
    (void) a1;
    (void) a2;
    (void) a3;
    (void) a4;
    (void) a5;

    return -1;
}
#endif
