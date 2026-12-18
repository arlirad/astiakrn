/*
 * Freestanding bring-up /sbin/init for RISC-V 32-bit.
 *
 * The kernel enters it in U-mode.  It stays resident by yielding forever,
 * which keeps the init process alive for bring-up tests without any libc:
 * the only ABI used is the Astia syscall convention (a7 = number, a0..a5 =
 * arguments, ecall).
 */

.section .text
.global _start
_start:
1:
    li a7, 9        /* SYS_YIELD */
    ecall
    j 1b
