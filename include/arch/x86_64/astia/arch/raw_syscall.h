#pragma once

/* Raw six-argument trap: the x86_64 syscall convention is
 * (rdi, rsi, rdx, r10, r8, r9) with the number in rax.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: rbx, rbp, r12-r15, rsp, rip and rflags - iretq restores them
 *   from the return image (src/arch/x86_64/cpu/syscall.S).
 * - Clobbered: rax (the result), the argument window rdi/rsi/rdx/r10/r8/r9
 *   (not restored; they are inputs only) and rcx/r11 (syscall/sysret
 *   scratch: return rip and rflags), which are declared.  The asm is the
 *   function's last statement, so no live value can sit in the clobbered
 *   registers afterwards.
 * - rflags is restored by iretq, so no "cc" clobber is declared. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    register long r10 __asm__("r10") = a3;
    register long r8 __asm__("r8")   = a4;
    register long r9 __asm__("r9")   = a5;
    long          ret;

    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");

    return ret;
}
