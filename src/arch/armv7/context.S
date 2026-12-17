/*
 * ARMv7-A context switch.
 *
 * The frame pushed here is exactly what context_prepare() lays out for a
 * fresh context: r4-r12 and the return address, ten words so the stack stays
 * 8-byte aligned as the AAPCS requires.
 *
 * TPIDRURO is the user thread pointer (TLS).  It is a coprocessor register,
 * not part of the integer frame, so the switch carries it in the context:
 * save the outgoing thread's value and install the incoming thread's before
 * resuming it.  A kernel thread has no TP and gets zero.  TPIDRPRW holds the
 * kernel's per-CPU index and is deliberately left alone.
 */

.syntax unified
.arm
.section .text, "ax"

.global armv7_context_switch
.type armv7_context_switch, %function
armv7_context_switch:
    push {r4-r12, lr}
    mrc p15, 0, r2, c13, c0, 3       /* r2 = outgoing TPIDRURO */
    str sp, [r0]
    str r2, [r0, #4]
    ldr sp, [r1]
    ldr r2, [r1, #4]
    mcr p15, 0, r2, c13, c0, 3       /* TPIDRURO = incoming thread pointer */
    pop {r4-r12, pc}
.size armv7_context_switch, . - armv7_context_switch

/* r4 holds the entry point and r5 the argument (see context_prepare). */
.global armv7_context_bootstrap
.type armv7_context_bootstrap, %function
armv7_context_bootstrap:
    mov r0, r5
    blx r4
1:
    wfi
    b 1b
.size armv7_context_bootstrap, . - armv7_context_bootstrap

/* Kernel context entry: r4 is a no-argument entry point. */
.global armv7_context_kernel_bootstrap
.type armv7_context_kernel_bootstrap, %function
armv7_context_kernel_bootstrap:
    blx r4
1:
    wfi
    b 1b
.size armv7_context_kernel_bootstrap, . - armv7_context_kernel_bootstrap

/*
 * User context entry: r4 entry, r5 user stack, r7/r8 first arguments.  The
 * user thread pointer was restored by the switch that entered this context
 * (TPIDRURO travels in the context).  SYS is the privileged alias of USR, so
 * the banked user stack is installed before the exception return.
 */
.global armv7_context_user_bootstrap
.type armv7_context_user_bootstrap, %function
armv7_context_user_bootstrap:
    cps #0x1f
    mov sp, r5
    cps #0x13
    mov r2, #0x10                   /* USR mode CPSR */
    msr spsr_cxsf, r2
    mov r0, r7
    mov r1, r8
    mov lr, r4
    movs pc, lr
.size armv7_context_user_bootstrap, . - armv7_context_user_bootstrap

/*
 * Forked user context entry.  context_prepare_fork() lays out, from the
 * restored stack pointer:
 *
 *   sp+0x00 context frame (r4-r12, pc)      - popped by armv7_context_switch
 *   sp+0x28 user sp
 *   sp+0x2c user lr
 *   sp+0x30 exception frame (r0-r12, lr, pc, cpsr)
 *
 * The user stack and link registers are banked, so install them through
 * their SYS alias, then rebuild the interrupted register image and return
 * to user mode with RFEIA - the same frame shape the SVC vector uses.
 */
.global armv7_context_user_fork_bootstrap
.type armv7_context_user_fork_bootstrap, %function
armv7_context_user_fork_bootstrap:
    ldr r2, [sp]
    ldr r3, [sp, #4]
    add sp, sp, #8
    cps #0x1f
    mov sp, r2
    mov lr, r3
    cps #0x13
    pop {r0-r12, lr}
    rfeia sp!
.size armv7_context_user_fork_bootstrap, . - armv7_context_user_fork_bootstrap
