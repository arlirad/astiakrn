/*
 * AArch64 cooperative context switch for the boot-CPU scheduler stage.
 *
 * The C++ side owns the context layout (src/arch/aarch64/context.hpp):
 *
 *   0x00 x19   0x08 x20   0x10 x21   0x18 x22
 *   0x20 x23   0x28 x24   0x30 x25   0x38 x26
 *   0x40 x27   0x48 x28   0x50 x29   0x58 x30 (LR)
 *   0x60 SP    0x68 DAIF  0x70 TPIDR_EL0
 *
 * Only x19-x28/FP/LR are callee-saved across an AAPCS64 call (Arm DDI 0487,
 * §5.1.1); SP is switched explicitly and DAIF is carried with the context so
 * interrupt masking survives a switch.  The scheduler masks before every
 * switch, so a restored DAIF never opens the gate behind the scheduler's back.
 * TPIDR_EL0 is the user thread pointer: the kernel never reads it, so a switch
 * must carry it with the thread instead of leaving the previous thread's value
 * in the register.
 */
.equ CONTEXT_X19,  0x00
.equ CONTEXT_X20,  0x08
.equ CONTEXT_X21,  0x10
.equ CONTEXT_X22,  0x18
.equ CONTEXT_X23,  0x20
.equ CONTEXT_X24,  0x28
.equ CONTEXT_X25,  0x30
.equ CONTEXT_X26,  0x38
.equ CONTEXT_X27,  0x40
.equ CONTEXT_X28,  0x48
.equ CONTEXT_FP,   0x50
.equ CONTEXT_LR,   0x58
.equ CONTEXT_SP,   0x60
.equ CONTEXT_DAIF, 0x68
.equ CONTEXT_TPIDR, 0x70

.section .text
.balign 4
.global context_switch
.type context_switch, %function
context_switch:
    stp x19, x20, [x0, #CONTEXT_X19]
    stp x21, x22, [x0, #CONTEXT_X21]
    stp x23, x24, [x0, #CONTEXT_X23]
    stp x25, x26, [x0, #CONTEXT_X25]
    stp x27, x28, [x0, #CONTEXT_X27]
    str x29, [x0, #CONTEXT_FP]
    str x30, [x0, #CONTEXT_LR]
    mov x9, sp
    str x9, [x0, #CONTEXT_SP]
    mrs x9, daif
    str x9, [x0, #CONTEXT_DAIF]
    mrs x9, tpidr_el0
    str x9, [x0, #CONTEXT_TPIDR]

    ldp x19, x20, [x1, #CONTEXT_X19]
    ldp x21, x22, [x1, #CONTEXT_X21]
    ldp x23, x24, [x1, #CONTEXT_X23]
    ldp x25, x26, [x1, #CONTEXT_X25]
    ldp x27, x28, [x1, #CONTEXT_X27]
    ldr x29, [x1, #CONTEXT_FP]
    ldr x9, [x1, #CONTEXT_SP]
    mov sp, x9
    ldr x9, [x1, #CONTEXT_DAIF]
    msr daif, x9
    ldr x9, [x1, #CONTEXT_TPIDR]
    msr tpidr_el0, x9
    ldr x30, [x1, #CONTEXT_LR]
    ret
.size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in x19 and the argument in x20; the C++ start hook opens the
 * interrupt gate, publishes the scheduler record, and calls entry(argument).
 * Returning from an entry point retires the context.
 */
.balign 4
.global astia_aarch64_context_bootstrap
.type astia_aarch64_context_bootstrap, %function
astia_aarch64_context_bootstrap:
    mov x0, x19
    mov x1, x20
    bl astia_aarch64_context_start
    b astia_aarch64_context_returned
.size astia_aarch64_context_bootstrap, . - astia_aarch64_context_bootstrap

/*
 * First entry of a fresh user context.  context_prepare_user_start stores the
 * user entry in x19, the user stack in x20, and the two ABI arguments in
 * x21/x22; SP is the thread's kernel stack.  Drop to EL0 with SPSR zeroed
 * (AArch64 EL0t, all interrupts open).  SP_EL1 keeps pointing at the kernel
 * stack, which is where an SVC or IRQ from EL0 will land.
 */
.balign 4
.global astia_aarch64_user_bootstrap
.type astia_aarch64_user_bootstrap, %function
astia_aarch64_user_bootstrap:
    msr elr_el1, x19
    msr sp_el0, x20
    mov x0, x21
    mov x1, x22
    mov x29, xzr
    mov x30, xzr
    msr spsr_el1, xzr
    eret
.size astia_aarch64_user_bootstrap, . - astia_aarch64_user_bootstrap

/*
 * First entry of a forked user context.  x19 points at a user_image built on
 * the child's kernel stack by context_prepare_fork (mode=ordinary, x0=0):
 *
 *   0x00 mode  0x08 x0..x5  0x38 elr  0x40 spsr  0x48 sp
 *   0x50 x19..x28          0xa0 x29   0xa8 x30
 *
 * Restore the parent's image and drop to EL0 with the child seeing fork() = 0.
 */
.equ USER_X0,   0x08
.equ USER_ELR,  0x38
.equ USER_SPSR, 0x40
.equ USER_SP,   0x48
.equ USER_CALLEE, 0x50
.equ USER_X29,  0xa0
.equ USER_X30,  0xa8

.balign 4
.global astia_aarch64_user_fork_bootstrap
.type astia_aarch64_user_fork_bootstrap, %function
astia_aarch64_user_fork_bootstrap:
    mov x10, x19
    ldr x9, [x10, #USER_ELR]
    msr elr_el1, x9
    ldr x9, [x10, #USER_SPSR]
    msr spsr_el1, x9
    ldr x9, [x10, #USER_SP]
    msr sp_el0, x9
    ldp x0, x1, [x10, #USER_X0]
    ldp x2, x3, [x10, #USER_X0 + 16]
    ldp x4, x5, [x10, #USER_X0 + 32]
    ldp x20, x21, [x10, #USER_CALLEE + 8]
    ldp x22, x23, [x10, #USER_CALLEE + 24]
    ldp x24, x25, [x10, #USER_CALLEE + 40]
    ldp x26, x27, [x10, #USER_CALLEE + 56]
    ldr x28, [x10, #USER_CALLEE + 72]
    ldr x19, [x10, #USER_CALLEE]
    ldp x29, x30, [x10, #USER_X29]
    eret
.size astia_aarch64_user_fork_bootstrap, . - astia_aarch64_user_fork_bootstrap
