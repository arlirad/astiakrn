/*
 * RISC-V cooperative context switch for the generic scheduler.
 *
 * The C++ side owns the layout (src/arch/riscv64/context.hpp):
 *
 *   0x00 ra   0x08 sp   0x10 s0 ... 0x68 s11
 *
 * Only the callee-saved subset of the RISC-V calling convention survives a
 * normal call; sp is switched explicitly.  tp is not part of the switched
 * context: in S-mode it is this hart's per-CPU index (see cpu.cpp), and a
 * thread's user thread pointer travels in its trap frame or user image.  The
 * first-entry user bootstrap stages it in s4 (see astia_riscv64_user_start).
 */

.equ CONTEXT_RA,  0x00
.equ CONTEXT_SP,  0x08
.equ CONTEXT_S0,  0x10

/* exception_frame_size in include/arch/riscv64/astia/arch/exception_frame.hpp */
.equ TRAP_FRAME_SIZE, 0x230

.macro ZERO_FP_REGS
    .option push
    .option arch, +d
    li t0, 0
    fmv.d.x f0, t0
    fmv.d.x f1, t0
    fmv.d.x f2, t0
    fmv.d.x f3, t0
    fmv.d.x f4, t0
    fmv.d.x f5, t0
    fmv.d.x f6, t0
    fmv.d.x f7, t0
    fmv.d.x f8, t0
    fmv.d.x f9, t0
    fmv.d.x f10, t0
    fmv.d.x f11, t0
    fmv.d.x f12, t0
    fmv.d.x f13, t0
    fmv.d.x f14, t0
    fmv.d.x f15, t0
    fmv.d.x f16, t0
    fmv.d.x f17, t0
    fmv.d.x f18, t0
    fmv.d.x f19, t0
    fmv.d.x f20, t0
    fmv.d.x f21, t0
    fmv.d.x f22, t0
    fmv.d.x f23, t0
    fmv.d.x f24, t0
    fmv.d.x f25, t0
    fmv.d.x f26, t0
    fmv.d.x f27, t0
    fmv.d.x f28, t0
    fmv.d.x f29, t0
    fmv.d.x f30, t0
    fmv.d.x f31, t0
    fscsr t0
    .option pop
.endm

.macro RESTORE_FP_REGS image
    .option push
    .option arch, +d
    fld f0, 200(\image)
    fld f1, 208(\image)
    fld f2, 216(\image)
    fld f3, 224(\image)
    fld f4, 232(\image)
    fld f5, 240(\image)
    fld f6, 248(\image)
    fld f7, 256(\image)
    fld f8, 264(\image)
    fld f9, 272(\image)
    fld f10, 280(\image)
    fld f11, 288(\image)
    fld f12, 296(\image)
    fld f13, 304(\image)
    fld f14, 312(\image)
    fld f15, 320(\image)
    fld f16, 328(\image)
    fld f17, 336(\image)
    fld f18, 344(\image)
    fld f19, 352(\image)
    fld f20, 360(\image)
    fld f21, 368(\image)
    fld f22, 376(\image)
    fld f23, 384(\image)
    fld f24, 392(\image)
    fld f25, 400(\image)
    fld f26, 408(\image)
    fld f27, 416(\image)
    fld f28, 424(\image)
    fld f29, 432(\image)
    fld f30, 440(\image)
    fld f31, 448(\image)
    ld t1, 456(\image)
    fscsr t1
    .option pop
.endm

.section .text
.balign 4
.global context_switch
.type context_switch, @function
context_switch:
    sd x1, CONTEXT_RA(a0)
    sd x2, CONTEXT_SP(a0)
    sd x8, CONTEXT_S0 + 0*8(a0)
    sd x9, CONTEXT_S0 + 1*8(a0)
    sd x18, CONTEXT_S0 + 2*8(a0)
    sd x19, CONTEXT_S0 + 3*8(a0)
    sd x20, CONTEXT_S0 + 4*8(a0)
    sd x21, CONTEXT_S0 + 5*8(a0)
    sd x22, CONTEXT_S0 + 6*8(a0)
    sd x23, CONTEXT_S0 + 7*8(a0)
    sd x24, CONTEXT_S0 + 8*8(a0)
    sd x25, CONTEXT_S0 + 9*8(a0)
    sd x26, CONTEXT_S0 + 10*8(a0)
    sd x27, CONTEXT_S0 + 11*8(a0)

    ld x1, CONTEXT_RA(a1)
    ld x2, CONTEXT_SP(a1)
    ld x8, CONTEXT_S0 + 0*8(a1)
    ld x9, CONTEXT_S0 + 1*8(a1)
    ld x18, CONTEXT_S0 + 2*8(a1)
    ld x19, CONTEXT_S0 + 3*8(a1)
    ld x20, CONTEXT_S0 + 4*8(a1)
    ld x21, CONTEXT_S0 + 5*8(a1)
    ld x22, CONTEXT_S0 + 6*8(a1)
    ld x23, CONTEXT_S0 + 7*8(a1)
    ld x24, CONTEXT_S0 + 8*8(a1)
    ld x25, CONTEXT_S0 + 9*8(a1)
    ld x26, CONTEXT_S0 + 10*8(a1)
    ld x27, CONTEXT_S0 + 11*8(a1)
    ret
.size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel stores the
 * entry point in s0; returning from it retires the context.
 */
.balign 4
.global astia_riscv64_context_bootstrap
.type astia_riscv64_context_bootstrap, @function
astia_riscv64_context_bootstrap:
    mv a0, s0
    jalr a0
    call astia_riscv64_context_returned
.size astia_riscv64_context_bootstrap, . - astia_riscv64_context_bootstrap

/*
 * First entry of a fresh user context.  context_prepare_user_start stores the
 * user entry in s0, the user stack in s1, argument0/1 in s2/s3 and the thread
 * pointer in s4; sp is the thread's kernel stack.  The kernel stack is
 * published in sscratch for the trap entry and sret drops to U-mode.
 */
.balign 4
.global astia_riscv64_user_start
.type astia_riscv64_user_start, @function
astia_riscv64_user_start:
    csrw sscratch, sp
    /* Hand this hart's per-CPU index to the trap entry (frame x0 slot):
       tp becomes the user thread pointer below. */
    addi t0, sp, -TRAP_FRAME_SIZE
    sd tp, 0(t0)
    mv a0, s2
    mv a1, s3
    mv tp, s4
    csrw sepc, s0
    mv sp, s1
    li t0, 0x102            /* SIE | SPP */
    csrc sstatus, t0
    /* Start with a defined, per-thread FP image. */
    li t0, 0x2000
    csrs sstatus, t0
    ZERO_FP_REGS
    li t0, 0x6000
    csrc sstatus, t0
    li t0, 0x2000
    csrs sstatus, t0
    li t0, 0x20             /* SPIE: interrupts open in U-mode */
    csrs sstatus, t0
    sret
.size astia_riscv64_user_start, . - astia_riscv64_user_start

/*
 * First entry of a forked user context.  context_prepare_fork stores a
 * user_image (see context.hpp) on the child's kernel stack and sets s0 to it;
 * sp is the kernel stack top.  Restore the parent's image, publish the kernel
 * stack in sscratch for the trap entry, and drop to U-mode with a0 = 0 - the
 * child's fork() return value.
 */
.balign 4
.global astia_riscv64_user_fork_bootstrap
.type astia_riscv64_user_fork_bootstrap, @function
astia_riscv64_user_fork_bootstrap:
    mv t0, s0
    csrw sscratch, sp
    /* Same handoff as user_start: sp is the kernel stack top here and the
       image below never reaches the frame's x0 slot. */
    addi t1, sp, -TRAP_FRAME_SIZE
    sd tp, 0(t1)

    ld t1, 56(t0)
    csrw sepc, t1

    ld t1, 64(t0)
    li t2, ~0x2
    and t1, t1, t2
    mv t3, t1
    li t1, 0x6000
    csrs sstatus, t1
    RESTORE_FP_REGS t0
    csrw sstatus, t3

    ld x8, 80(t0)
    ld x9, 88(t0)
    ld x18, 96(t0)
    ld x19, 104(t0)
    ld x20, 112(t0)
    ld x21, 120(t0)
    ld x22, 128(t0)
    ld x23, 136(t0)
    ld x24, 144(t0)
    ld x25, 152(t0)
    ld x26, 160(t0)
    ld x27, 168(t0)

    ld x4, 184(t0)
    ld x3, 192(t0)
    ld x1, 176(t0)
    ld x11, 16(t0)
    ld x12, 24(t0)
    ld x13, 32(t0)
    ld x14, 40(t0)
    ld x15, 48(t0)
    ld x2, 72(t0)
    li x10, 0
    sret
.size astia_riscv64_user_fork_bootstrap, . - astia_riscv64_user_fork_bootstrap
