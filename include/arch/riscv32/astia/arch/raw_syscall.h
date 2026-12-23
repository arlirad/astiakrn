#pragma once

/* Raw six-argument trap: the RISC-V syscall convention is a0..a5 with the
 * number in a7 and the return value in a0.  On RV32 `long` is one XLEN.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: x1 and x3-x31 plus sp are restored from the frame before
 *   sret (src/arch/riscv32/exception.S); tp is handled separately.  The
 *   argument registers a1-a5 and the number a7 therefore survive.
 * - Clobbered: a0 (result) and memory.  RISC-V has no condition-code
 *   register, so no "cc" clobber exists. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long x10 __asm__("a0") = a0;
    register long x11 __asm__("a1") = a1;
    register long x12 __asm__("a2") = a2;
    register long x13 __asm__("a3") = a3;
    register long x14 __asm__("a4") = a4;
    register long x15 __asm__("a5") = a5;
    register long x17 __asm__("a7") = nr;

    __asm__ volatile("ecall"
                     : "+r"(x10)
                     : "r"(x11), "r"(x12), "r"(x13), "r"(x14), "r"(x15), "r"(x17)
                     : "memory");

    return x10;
}
