/*
 * Freestanding bring-up /sbin/init for SPARC V9 (sun4u).
 *
 * The kernel enters it in user mode (ring 3).  It proves the ta syscall
 * entry with one call - SYS_GETPID, number 10 in %g1, the sun4u vector
 * 0x6d - then spins forever keeping the result in %o0, which is also what
 * keeps the init process resident for the bring-up test.
 */

.section .text
.global _start
.type _start, #function
_start:
    mov 10, %g1
    ta 0x6d
1:
    ba 1b
    nop
.size _start, . - _start
