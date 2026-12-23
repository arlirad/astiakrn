#pragma once

/* Raw six-argument trap: ARMv7 passes the syscall number in r7 and the
 * arguments in r0-r6, with the result returned in r0.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: the trap return restores the interrupted user context,
 *   including the callee-saved r4-r11.  r7 is both the syscall number and a
 *   callee-saved register, so the compiler legitimately keeps live values
 *   in it: the kernel entry MUST preserve r7 (the libc raw_syscall.S bug
 *   that bit SSH was this exact class).
 * - Clobbered: r0 (result) and the caller-saved scratch r1-r3/r12/lr;
 *   memory and cc are declared ("cc" is conservative - the return restores
 *   the user CPSR flags). */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long r0 __asm__("r0") = a0;
    register long r1 __asm__("r1") = a1;
    register long r2 __asm__("r2") = a2;
    register long r3 __asm__("r3") = a3;
    register long r4 __asm__("r4") = a4;
    register long r5 __asm__("r5") = a5;
    register long r7 __asm__("r7") = nr;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory", "cc");

    return r0;
}
