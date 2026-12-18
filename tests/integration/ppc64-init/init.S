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

    /* Dirty the callee-saved FP and vector registers before spinning
       across a decrementer tick: the interrupt handler and any context
       switch it triggers must preserve them. */
    addi 9, 1, -64
    lis 5, 0x4008
    sldi 5, 5, 32     /* 0x4008000000000000 = 3.0 */
    std 5, 0(9)
    lfd 14, 0(9)
    li 6, 0x5a
    std 6, 0(9)
    lvx 20, 0, 9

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

    /* Force a scheduler pass: with no other runnable thread this switches
       to idle and back, i.e. through context_switch, which must save and
       restore the FP/vector state. */
    li 0, 9           /* SYS_YIELD */
    sc

    /* Verify f14 and v20 survived the tick and the switch. */
    stfd 14, 0(9)
    ld 8, 0(9)
    cmpld 8, 5
    bne 3f
    stvx 20, 0, 9
    ld 8, 0(9)
    cmpld 8, 6
    bne 4f

    li 0, 8           /* SYS_EXIT */
    li 3, 0x5a
    sc
3:  li 0, 8           /* FP state was clobbered */
    li 3, 0x5b
    sc
4:  li 0, 8           /* vector state was clobbered */
    li 3, 0x5c
    sc
1:  b 1b
    .size _start, . - _start
