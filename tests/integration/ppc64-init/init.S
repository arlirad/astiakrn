/*
 * Minimal static PPC64 ELFv2 /sbin/init for the ppc64 M2b smoke boot.
 *
 * The Astia ABI has no synchronous write syscall: r0 = number, r3-r8 =
 * arguments, r3 = return, CR0.SO = error.  Ask for the pid and exit with a
 * magic status; the kernel's reap log line is the user-mode marker.
 */
    .section .text
    .globl _start
    .type _start, @function
_start:
    li 0, 10          /* SYS_GETPID */
    sc
    li 0, 8           /* SYS_EXIT */
    li 3, 0x5a
    sc
1:  b 1b
    .size _start, . - _start
