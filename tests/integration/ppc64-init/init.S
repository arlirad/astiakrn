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

    /* Spin across at least one decrementer tick (the kernel ticks at
       100 Hz): the timer handler must return with the interrupted user
       r1 intact. */
    li 3, 0
    lis 4, 0x0400     /* 64M iterations */
1:  addi 3, 3, 1
    cmpld 3, 4
    blt 1b

    /* If r1 had been replaced by the kernel exception stack, this store
       would fault in problem state instead of touching our own stack. */
    stdu 1, -16(1)
    addi 1, 1, 16

    li 0, 8           /* SYS_EXIT */
    li 3, 0x5a
    sc
1:  b 1b
    .size _start, . - _start
