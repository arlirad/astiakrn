#pragma once

/* Raw six-argument trap for i686: the i386 convention keeps the number in
 * eax and the first five arguments in ebx, ecx, edx, esi, edi.  ebp is the
 * kernel's frame pointer, so the sixth argument is pushed on the stack
 * before the trap (read by the entry as the word above the return address)
 * and dropped afterwards. */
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
