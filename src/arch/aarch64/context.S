/*
 * AArch64 cooperative context switch for the boot-CPU scheduler stage.
 *
 * The C++ side owns the context layout (src/arch/aarch64/context.hpp):
 *
 *   0x00 x19   0x08 x20   0x10 x21   0x18 x22
 *   0x20 x23   0x28 x24   0x30 x25   0x38 x26
 *   0x40 x27   0x48 x28   0x50 x29   0x58 x30 (LR)
 *   0x60 SP    0x68 DAIF  0x70 TPIDR_EL0
 *   0x80 q0-q31 (two doublewords each)   0x280 FPSR   0x288 FPCR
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
.equ CONTEXT_FPSIMD,   0x80
.equ CONTEXT_FPSR, 0x280
.equ CONTEXT_FPCR, 0x288

/* FPSIMD block of astia_aarch64_signal_context_t (signal_context.h). */
.equ SIGNAL_FPSR, 0xd0
.equ SIGNAL_FPCR, 0xd8
.equ SIGNAL_Q,    0xe0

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

    /* The FPSIMD file belongs to the user thread being switched out: EL0 may
       use it (CPACR_EL1.FPEN) even though the kernel never does. */
    stp q0, q1, [x0, #CONTEXT_FPSIMD + 0]
    stp q2, q3, [x0, #CONTEXT_FPSIMD + 32]
    stp q4, q5, [x0, #CONTEXT_FPSIMD + 64]
    stp q6, q7, [x0, #CONTEXT_FPSIMD + 96]
    stp q8, q9, [x0, #CONTEXT_FPSIMD + 128]
    stp q10, q11, [x0, #CONTEXT_FPSIMD + 160]
    stp q12, q13, [x0, #CONTEXT_FPSIMD + 192]
    stp q14, q15, [x0, #CONTEXT_FPSIMD + 224]
    stp q16, q17, [x0, #CONTEXT_FPSIMD + 256]
    stp q18, q19, [x0, #CONTEXT_FPSIMD + 288]
    stp q20, q21, [x0, #CONTEXT_FPSIMD + 320]
    stp q22, q23, [x0, #CONTEXT_FPSIMD + 352]
    stp q24, q25, [x0, #CONTEXT_FPSIMD + 384]
    stp q26, q27, [x0, #CONTEXT_FPSIMD + 416]
    stp q28, q29, [x0, #CONTEXT_FPSIMD + 448]
    stp q30, q31, [x0, #CONTEXT_FPSIMD + 480]
    mrs x9, fpsr
    str x9, [x0, #CONTEXT_FPSR]
    mrs x9, fpcr
    str x9, [x0, #CONTEXT_FPCR]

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

    ldp q0, q1, [x1, #CONTEXT_FPSIMD + 0]
    ldp q2, q3, [x1, #CONTEXT_FPSIMD + 32]
    ldp q4, q5, [x1, #CONTEXT_FPSIMD + 64]
    ldp q6, q7, [x1, #CONTEXT_FPSIMD + 96]
    ldp q8, q9, [x1, #CONTEXT_FPSIMD + 128]
    ldp q10, q11, [x1, #CONTEXT_FPSIMD + 160]
    ldp q12, q13, [x1, #CONTEXT_FPSIMD + 192]
    ldp q14, q15, [x1, #CONTEXT_FPSIMD + 224]
    ldp q16, q17, [x1, #CONTEXT_FPSIMD + 256]
    ldp q18, q19, [x1, #CONTEXT_FPSIMD + 288]
    ldp q20, q21, [x1, #CONTEXT_FPSIMD + 320]
    ldp q22, q23, [x1, #CONTEXT_FPSIMD + 352]
    ldp q24, q25, [x1, #CONTEXT_FPSIMD + 384]
    ldp q26, q27, [x1, #CONTEXT_FPSIMD + 416]
    ldp q28, q29, [x1, #CONTEXT_FPSIMD + 448]
    ldp q30, q31, [x1, #CONTEXT_FPSIMD + 480]
    ldr x9, [x1, #CONTEXT_FPSR]
    msr fpsr, x9
    ldr x9, [x1, #CONTEXT_FPCR]
    msr fpcr, x9

    ldr x30, [x1, #CONTEXT_LR]
    ret
.size context_switch, . - context_switch

/* void astia_aarch64_context_snapshot_fp(context* value)
 *
 * Fork helper: copy the caller's live FPSIMD file into the child context.
 * It only stores the registers, so it leaves both the FP file and every
 * callee-saved GPR untouched; x9 is caller-saved scratch. */
.balign 4
.global astia_aarch64_context_snapshot_fp
.type astia_aarch64_context_snapshot_fp, %function
astia_aarch64_context_snapshot_fp:
    stp q0, q1, [x0, #CONTEXT_FPSIMD + 0]
    stp q2, q3, [x0, #CONTEXT_FPSIMD + 32]
    stp q4, q5, [x0, #CONTEXT_FPSIMD + 64]
    stp q6, q7, [x0, #CONTEXT_FPSIMD + 96]
    stp q8, q9, [x0, #CONTEXT_FPSIMD + 128]
    stp q10, q11, [x0, #CONTEXT_FPSIMD + 160]
    stp q12, q13, [x0, #CONTEXT_FPSIMD + 192]
    stp q14, q15, [x0, #CONTEXT_FPSIMD + 224]
    stp q16, q17, [x0, #CONTEXT_FPSIMD + 256]
    stp q18, q19, [x0, #CONTEXT_FPSIMD + 288]
    stp q20, q21, [x0, #CONTEXT_FPSIMD + 320]
    stp q22, q23, [x0, #CONTEXT_FPSIMD + 352]
    stp q24, q25, [x0, #CONTEXT_FPSIMD + 384]
    stp q26, q27, [x0, #CONTEXT_FPSIMD + 416]
    stp q28, q29, [x0, #CONTEXT_FPSIMD + 448]
    stp q30, q31, [x0, #CONTEXT_FPSIMD + 480]
    mrs x9, fpsr
    str x9, [x0, #CONTEXT_FPSR]
    mrs x9, fpcr
    str x9, [x0, #CONTEXT_FPCR]
    ret
.size astia_aarch64_context_snapshot_fp, . - astia_aarch64_context_snapshot_fp

/* void astia_aarch64_capture_signal_fp(void* context)
 *
 * Signal delivery: the kernel has not touched FP since the trap, so the
 * live file is the interrupted user's.  Stores only; x9 is scratch. */
.balign 4
.global astia_aarch64_capture_signal_fp
.type astia_aarch64_capture_signal_fp, %function
astia_aarch64_capture_signal_fp:
    stp q0, q1, [x0, #SIGNAL_Q + 0]
    stp q2, q3, [x0, #SIGNAL_Q + 32]
    stp q4, q5, [x0, #SIGNAL_Q + 64]
    stp q6, q7, [x0, #SIGNAL_Q + 96]
    stp q8, q9, [x0, #SIGNAL_Q + 128]
    stp q10, q11, [x0, #SIGNAL_Q + 160]
    stp q12, q13, [x0, #SIGNAL_Q + 192]
    stp q14, q15, [x0, #SIGNAL_Q + 224]
    stp q16, q17, [x0, #SIGNAL_Q + 256]
    stp q18, q19, [x0, #SIGNAL_Q + 288]
    stp q20, q21, [x0, #SIGNAL_Q + 320]
    stp q22, q23, [x0, #SIGNAL_Q + 352]
    stp q24, q25, [x0, #SIGNAL_Q + 384]
    stp q26, q27, [x0, #SIGNAL_Q + 416]
    stp q28, q29, [x0, #SIGNAL_Q + 448]
    stp q30, q31, [x0, #SIGNAL_Q + 480]
    mrs x9, fpsr
    str x9, [x0, #SIGNAL_FPSR]
    mrs x9, fpcr
    str x9, [x0, #SIGNAL_FPCR]
    ret
.size astia_aarch64_capture_signal_fp, . - astia_aarch64_capture_signal_fp

/* void astia_aarch64_restore_signal_fp(const void* context)
 *
 * Sigreturn: replace the whole FP file from the validated context.  This is
 * the last FP use before sret, so clobbering q0-q31 is the point, not a leak. */
.balign 4
.global astia_aarch64_restore_signal_fp
.type astia_aarch64_restore_signal_fp, %function
astia_aarch64_restore_signal_fp:
    ldp q0, q1, [x0, #SIGNAL_Q + 0]
    ldp q2, q3, [x0, #SIGNAL_Q + 32]
    ldp q4, q5, [x0, #SIGNAL_Q + 64]
    ldp q6, q7, [x0, #SIGNAL_Q + 96]
    ldp q8, q9, [x0, #SIGNAL_Q + 128]
    ldp q10, q11, [x0, #SIGNAL_Q + 160]
    ldp q12, q13, [x0, #SIGNAL_Q + 192]
    ldp q14, q15, [x0, #SIGNAL_Q + 224]
    ldp q16, q17, [x0, #SIGNAL_Q + 256]
    ldp q18, q19, [x0, #SIGNAL_Q + 288]
    ldp q20, q21, [x0, #SIGNAL_Q + 320]
    ldp q22, q23, [x0, #SIGNAL_Q + 352]
    ldp q24, q25, [x0, #SIGNAL_Q + 384]
    ldp q26, q27, [x0, #SIGNAL_Q + 416]
    ldp q28, q29, [x0, #SIGNAL_Q + 448]
    ldp q30, q31, [x0, #SIGNAL_Q + 480]
    ldr x9, [x0, #SIGNAL_FPSR]
    msr fpsr, x9
    ldr x9, [x0, #SIGNAL_FPCR]
    msr fpcr, x9
    ret
.size astia_aarch64_restore_signal_fp, . - astia_aarch64_restore_signal_fp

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
