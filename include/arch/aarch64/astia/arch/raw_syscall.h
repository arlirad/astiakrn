#pragma once

/* Raw six-argument trap: the AArch64 syscall convention is x0..x5 with the
 * number in x8.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: every GPR.  The return path restores ELR/SPSR, x0/x1, x2-x30
 *   and SP_EL0 from the exception frame (restore_exception_frame,
 *   src/arch/aarch64/exception.S), so the argument registers x1-x5 and the
 *   number x8 survive; only x0 carries the result.
 * - Clobbered: x0 (result) and memory.
 * - "cc" is declared conservatively: SPSR carries NZCV and is restored.
 * - FP/SIMD is out of scope: the kernel is built -mgeneral-regs-only. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;

    __asm__ volatile("svc 0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                     : "memory", "cc");

    return x0;
}
