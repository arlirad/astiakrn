/*
 * RISC-V 32-bit cooperative context switch for the generic scheduler.
 *
 * The C++ side owns the layout (src/arch/riscv32/context.hpp):
 *
 *   0x00 ra   0x04 sp   0x08 s0 ... 0x34 s11   0x38 tp
 *
 * Only the callee-saved subset of the RISC-V calling convention survives a
 * normal call; sp is switched explicitly and tp (the user thread pointer) is
 * carried with the context.
 */

#include "trap_state.hpp"

.equ CONTEXT_RA,  0x00
.equ CONTEXT_SP,  0x04
.equ CONTEXT_S0,  0x08
.equ CONTEXT_TP,  0x38
.equ CONTEXT_DEPTH,    0x3c
.equ CONTEXT_SSCRATCH, 0x40

.section .text
.balign 4
.global context_switch
.type context_switch, @function
context_switch:
    /* The nesting guard is per-thread: save the running thread's depth and
       restore the resumed thread's, so each suspended trap frame stays
       charged to the stack that holds it (astiakrn#690). */
    la t0, riscv32_cpus
    lw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
    sw t1, CONTEXT_DEPTH(a0)
    lw t1, CONTEXT_DEPTH(a1)
    sw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
    /* Diagnostic only: never restored.  Both sides of a switch are inside
       handlers, where sscratch is zero. */
    csrr t1, sscratch
    sw t1, CONTEXT_SSCRATCH(a0)

    sw x1, CONTEXT_RA(a0)
    sw x2, CONTEXT_SP(a0)
    sw x8, CONTEXT_S0 + 0*4(a0)
    sw x9, CONTEXT_S0 + 1*4(a0)
    sw x18, CONTEXT_S0 + 2*4(a0)
    sw x19, CONTEXT_S0 + 3*4(a0)
    sw x20, CONTEXT_S0 + 4*4(a0)
    sw x21, CONTEXT_S0 + 5*4(a0)
    sw x22, CONTEXT_S0 + 6*4(a0)
    sw x23, CONTEXT_S0 + 7*4(a0)
    sw x24, CONTEXT_S0 + 8*4(a0)
    sw x25, CONTEXT_S0 + 9*4(a0)
    sw x26, CONTEXT_S0 + 10*4(a0)
    sw x27, CONTEXT_S0 + 11*4(a0)
    sw x4, CONTEXT_TP(a0)

    lw x1, CONTEXT_RA(a1)
    lw x2, CONTEXT_SP(a1)
    lw x8, CONTEXT_S0 + 0*4(a1)
    lw x9, CONTEXT_S0 + 1*4(a1)
    lw x18, CONTEXT_S0 + 2*4(a1)
    lw x19, CONTEXT_S0 + 3*4(a1)
    lw x20, CONTEXT_S0 + 4*4(a1)
    lw x21, CONTEXT_S0 + 5*4(a1)
    lw x22, CONTEXT_S0 + 6*4(a1)
    lw x23, CONTEXT_S0 + 7*4(a1)
    lw x24, CONTEXT_S0 + 8*4(a1)
    lw x25, CONTEXT_S0 + 9*4(a1)
    lw x26, CONTEXT_S0 + 10*4(a1)
    lw x27, CONTEXT_S0 + 11*4(a1)
    lw x4, CONTEXT_TP(a1)
    ret
.size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel stores the
 * entry point in s0; returning from it retires the context.
 */
.balign 4
.global astia_riscv32_context_bootstrap
.type astia_riscv32_context_bootstrap, @function
astia_riscv32_context_bootstrap:
    mv a0, s0
    jalr a0
    call astia_riscv32_context_returned
.size astia_riscv32_context_bootstrap, . - astia_riscv32_context_bootstrap

/*
 * First entry of a fresh user context.  context_prepare_user_start stores the
 * user entry in s0, the user stack in s1, argument0/1 in s2/s3 and the thread
 * pointer in s4; sp is the thread's kernel stack.  The kernel stack is
 * published in sscratch for the trap entry and sret drops to U-mode.
 */
.balign 4
.global astia_riscv32_user_start
.type astia_riscv32_user_start, @function
astia_riscv32_user_start:
    csrw sscratch, sp
    mv a0, s2
    mv a1, s3
    mv tp, s4
    csrw sepc, s0
    mv sp, s1
    li t0, 0x102            /* SIE | SPP */
    csrc sstatus, t0
    li t0, 0x20             /* SPIE: interrupts open in U-mode */
    csrs sstatus, t0
    sret
.size astia_riscv32_user_start, . - astia_riscv32_user_start

/* Forked child entry: s0 points at the user_image copied onto this kernel
   stack.  Restore the parent's frame, make fork() read 0, drop to U-mode. */
.balign 4
.global astia_riscv32_user_fork_bootstrap
.type astia_riscv32_user_fork_bootstrap, @function
astia_riscv32_user_fork_bootstrap:
    mv t0, s0
    csrw sscratch, sp
    /* Same handoff as user_start: the frame below never reaches the x0
       slot, so tp parks there. */
    addi t1, sp, -RISCV32_TRAP_FRAME_BYTES
    sw tp, 0(t1)

    lw t1, 28(t0)              /* sepc */
    csrw sepc, t1

    lw t1, 32(t0)              /* sstatus */
    li t2, ~0x2               /* SIE stays closed until sret */
    and t1, t1, t2
    li t2, 0x6000             /* FP is scoped out: clear FS */
    not t2, t2
    and t1, t1, t2
    csrw sstatus, t1

    lw x8, 40(t0)
    lw x9, 44(t0)
    lw x18, 48(t0)
    lw x19, 52(t0)
    lw x20, 56(t0)
    lw x21, 60(t0)
    lw x22, 64(t0)
    lw x23, 68(t0)
    lw x24, 72(t0)
    lw x25, 76(t0)
    lw x26, 80(t0)
    lw x27, 84(t0)

    lw x4, 92(t0)             /* tp */
    lw x3, 96(t0)             /* gp */
    lw x1, 88(t0)             /* ra */
    lw x11, 8(t0)
    lw x12, 12(t0)
    lw x13, 16(t0)
    lw x14, 20(t0)
    lw x15, 24(t0)
    lw x2, 36(t0)             /* sp */
    li x10, 0                 /* fork() returns 0 in the child */
    sret
.size astia_riscv32_user_fork_bootstrap, . - astia_riscv32_user_fork_bootstrap
