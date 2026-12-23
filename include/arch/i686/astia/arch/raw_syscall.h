#pragma once

/* Raw six-argument trap for i686: the i386 convention keeps the number in
 * eax and the first five arguments in ebx, ecx, edx, esi, edi.  ebp is the
 * kernel's frame pointer, so the sixth argument is pushed on the stack
 * before the trap (read by the entry as the word above the return address)
 * and dropped afterwards.
 *
 * Register contract across the trap (astiakrn#865):
 * - Preserved: the iret return restores the saved user context, including
 *   the callee-saved ebx, esi, edi and ebp.  The argument registers are
 *   therefore safe as inputs; only eax carries the result.
 * - Clobbered: eax (result) and memory.  ecx/edx are caller-saved, so
 *   callers cannot assume them across the call even though the frame
 *   carries them. */
static inline long astia_raw6(long nr, long a0, long a1, long a2, long a3, long a4,
                              long a5) {
    long ret;

    __asm__ volatile("subl $8, %%esp\n\t"
                     "movl %[arg5], (%%esp)\n\t"
                     "int $0x80\n\t"
                     "addl $8, %%esp"
                     : "=a"(ret)
                     : "a"(nr), "b"(a0), "c"(a1), "d"(a2), "S"(a3),
                       "D"(a4), [arg5] "r"(a5)
                     : "memory");

    return ret;
}
