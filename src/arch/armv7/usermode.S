/*
 * Enter unprivileged mode.
 *
 * r0 = entry point, r1 = user stack top.
 *
 * USR mode shares r0-r12 with SVC but has banked r13/r14, so the stack is
 * installed from SVC, then SPSR_svc is primed with the USR CPSR and MOVS PC
 * performs the exception return.
 */

.syntax unified
.arm
.section .text, "ax"

.global armv7_enter_user
.type armv7_enter_user, %function
armv7_enter_user:
    cps #0x1f              @ USR: install its banked stack pointer
    mov sp, r1
    cps #0x13              @ back to SVC

    mov r2, #0x10          @ USR mode CPSR
    msr spsr_cxsf, r2
    mov lr, r0
    movs pc, lr            @ exception return into USR mode
.size armv7_enter_user, . - armv7_enter_user
