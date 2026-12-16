/*
 * ARMv7-A context switch.
 *
 * The frame pushed here is exactly what context_prepare() lays out for a
 * fresh context: r4-r12 and the return address, ten words so the stack stays
 * 8-byte aligned as the AAPCS requires.
 */

.syntax unified.arm.section.text,
    "ax"

        .global armv7_context_switch.type armv7_context_switch,
    % function armv7_context_switch : push{r4 - r12, lr} str sp, [r0] ldr sp,
    [r1] pop { r4 - r12, pc }.size armv7_context_switch,
    .- armv7_context_switch

            /* r4 holds the entry point and r5 the argument (see context_prepare). */
            .global armv7_context_bootstrap.type armv7_context_bootstrap,
    % function armv7_context_bootstrap : mov r0,
    r5 blx r4 1 : wfi b 1b .size armv7_context_bootstrap,
    .- armv7_context_bootstrap

            /* Kernel context entry: r4 is a no-argument entry point. */
            .global armv7_context_kernel_bootstrap.type armv7_context_kernel_bootstrap,
    % function armv7_context_kernel_bootstrap : blx r4 1
    : wfi b 1b .size armv7_context_kernel_bootstrap,
    .- armv7_context_kernel_bootstrap

            /*
             * User context entry: r4 entry, r5 user stack, r6 thread pointer,
             * r7/r8 first arguments.  SYS is the privileged alias of USR, so the banked
             * user stack is installed before the exception return.
             */
            .global armv7_context_user_bootstrap.type armv7_context_user_bootstrap,
    % function armv7_context_user_bootstrap : mcr p15, 0, r6, c13, c0,
    2 /* TPIDRURW = thread pointer */
    cps #0x1f mov sp,
    r5 cps #0x13 mov r2,
    #0x10 /* USR mode CPSR */
    msr    spsr_cxsf,
    r2 mov r0, r7 mov r1, r8 mov lr, r4 movs pc, lr.size armv7_context_user_bootstrap,
    .- armv7_context_user_bootstrap
