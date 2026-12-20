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
 *
 * The VFP/NEON file travels the same way.  CP10/CP11 are enabled at boot
 * (start.S and the SMP entry), so the switch can move d0-d31 and FPSCR
 * directly; the kernel itself is soft-float and touches no VFP register, so
 * the live file between an exception and this switch is exactly the
 * interrupted thread's.  Cortex-A15 has 32 doubles; the Cortex-A10 (sun4i)
 * has 16 and touching d16 is an undefined instruction, so the high half is
 * guarded by MVFR0[19:16] (0 = 16 registers, 1 = 32).
 */

.syntax unified
.arm
.fpu vfpv4
.section .text, "ax"

.global armv7_context_switch
.type armv7_context_switch, %function
armv7_context_switch:
    push {r4-r12, lr}
    mrc p15, 0, r2, c13, c0, 3       /* r2 = outgoing TPIDRURO */
    str sp, [r0]
    str r2, [r0, #4]

    /* Save the outgoing VFP/NEON file. */
    vmrs r2, fpscr
    str r2, [r0, #16]
    add r2, r0, #20
    vstmia r2!, {d0-d15}
    vmrs r3, mvfr0
    and r3, r3, #0x000f0000
    cmp r3, #0x00010000
    bne .Lswitch_saved_high
    vstmia r2, {d16-d31}
.Lswitch_saved_high:

    /* Install the incoming file. */
    ldr r2, [r1, #16]
    add r3, r1, #20
    vldmia r3!, {d0-d15}
    vmrs r12, mvfr0
    and r12, r12, #0x000f0000
    cmp r12, #0x00010000
    bne .Lswitch_loaded_high
    vldmia r3, {d16-d31}
.Lswitch_loaded_high:
    vmsr fpscr, r2

    ldr sp, [r1]
    ldr r2, [r1, #4]
    mcr p15, 0, r2, c13, c0, 3       /* TPIDRURO = incoming thread pointer */
    pop {r4-r12, pc}
.size armv7_context_switch, . - armv7_context_switch

/*
 * armv7_vfp_save(void* state) / armv7_vfp_restore(const void* state).
 *
 * `state` is { u32 fpscr; u32 d[64]; } - the shared VFP area layout of
 * arch::vfp_state and the signal context.  These are the only C-callable
 * VFP movers in the port; keeping them in asm lets the kernel stay
 * soft-float while the signal and fork paths still capture the file.
 */
.global armv7_vfp_save
.type armv7_vfp_save, %function
armv7_vfp_save:
    vmrs r1, fpscr
    str r1, [r0]
    add r0, r0, #4
    vstmia r0!, {d0-d15}
    vmrs r2, mvfr0
    and r2, r2, #0x000f0000
    cmp r2, #0x00010000
    bne .Lvfp_save_done
    vstmia r0, {d16-d31}
.Lvfp_save_done:
    bx lr
.size armv7_vfp_save, . - armv7_vfp_save

.global armv7_vfp_restore
.type armv7_vfp_restore, %function
armv7_vfp_restore:
    ldr r1, [r0]
    add r0, r0, #4
    vldmia r0!, {d0-d15}
    vmrs r2, mvfr0
    and r2, r2, #0x000f0000
    cmp r2, #0x00010000
    bne .Lvfp_restore_fpscr
    vldmia r0, {d16-d31}
.Lvfp_restore_fpscr:
    vmsr fpscr, r1
    bx lr
.size armv7_vfp_restore, . - armv7_vfp_restore

/*
 * bool armv7_vfp_take_exception(void)
 *
 * A VFP instruction that traps arrives at the undefined vector with
 * FPEXC.EX set.  Report it and clear EX so the thread can resume (the FPSCR
 * exception flags stay for the handler); false means an ordinary undefined
 * instruction, including a VFP instruction on a core where the unit is
 * unavailable.  See the undefined dispatcher for the signal mapping.
 */
.global armv7_vfp_take_exception
.type armv7_vfp_take_exception, %function
armv7_vfp_take_exception:
    vmrs r0, fpexc
    tst r0, #0x80000000
    beq 1f
    bic r0, r0, #0x80000000
    vmsr fpexc, r0
    mov r0, #1
    bx lr
1:
    mov r0, #0
    bx lr
.size armv7_vfp_take_exception, . - armv7_vfp_take_exception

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
