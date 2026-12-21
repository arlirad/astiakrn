/*
 * Faulting bring-up /sbin/init for MIPS64.
 *
 * The kernel enters it in user mode and it loads from an unmapped user page.
 * The fault-to-signal path (#621) must deliver SIGSEGV and terminate the
 * process with the default action; a kernel that only prints and halts, or
 * that retries the faulting instruction forever, never reaches the reap
 * report.  There is no handler: the observable marker is the kernel's
 * "init exited" line with the signal status.
 */
    .set noreorder

    .section .text
    .globl _start
_start:
    li      $4, 0x10000000          /* unmapped USEG page */
    ld      $5, 0($4)               /* fault on purpose */
1:
    b       1b
    nop
