/*
 * ARMv7-A context switch.
 *
 * The frame pushed here is exactly what context_prepare() lays out for a
 * fresh context: r4-r12 and the return address, ten words so the stack stays
 * 8-byte aligned as the AAPCS requires.
 */

.syntax unified
.arm
.section .text, "ax"

.global armv7_context_switch
.type armv7_context_switch, %function
armv7_context_switch:
    push {r4-r12, lr}
    str sp, [r0]
    ldr sp, [r1]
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
