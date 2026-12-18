/*
 * Freestanding bring-up /sbin/init for MIPS64.
 *
 * The kernel enters it in user mode.  It stays resident by yielding forever,
 * which keeps the init process alive for bring-up tests without any libc: the
 * only ABI used is the Astia syscall convention (v0 = number, a0..a5 =
 * arguments, syscall).
 */
    .set noreorder

    .section .text
    .globl _start
_start:
1:
    li      $2, 9                   /* SYS_YIELD */
    syscall
    b       1b
    nop
