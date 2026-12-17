/*
 * Freestanding bring-up /sbin/init for SPARC V9 (sun4u).
 *
 * The kernel enters it in user mode (ring 3).  SPARC64 has no Astia
 * syscall entry yet (no `ta` handler), so this stub makes no syscall at
 * all: it spins forever, which keeps the init process resident so the
 * kernel log line "init launched pid=1" is the bring-up success signal.
 */

.section .text
.global _start
.type _start, #function
_start:
1:
    ba 1b
    nop
.size _start, . - _start
