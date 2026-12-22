/*
 * Freestanding bring-up /sbin/init for SPARC V9 (sun4u).
 *
 * The kernel enters it in user mode (ring 3).  It exercises the ta entry
 * twice - SYS_GETPID (10) and SYS_EXIT (8) with the pid as the status - so
 * the bring-up log shows the syscall round trip, the thread exit and the
 * kernel reaping init.
 */

.section .text
.global _start
.type _start, #function
_start:
    mov 10, %g1
    ta 0x6d
    mov 8, %g1
    ta 0x6d
1:
    ba 1b
    nop
.size _start, . - _start
