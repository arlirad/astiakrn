/*
 * RISC-V 64-bit supervisor trap vector and entry stub.
 *
 * stvec is programmed in direct mode.  sscratch is the stack handoff:
 * while running in U-mode it holds the kernel stack top, while in S-mode
 * it is zero.  The entry swaps sp with sscratch without clobbering any
 * general register: from U-mode sp becomes the kernel stack and sscratch
 * the user sp; from S-mode the swap yields zero and is undone.
 *
 * tp is this hart's per-CPU index while in S-mode (see cpu.cpp) and the
 * user thread pointer while in U-mode.  The entry saves the latter with the
 * rest of the register file and, for U-mode traps, reloads the index from
 * the frame's x0 slot, where the last U-mode return stashed it.
 *
 * The stub saves the full integer register file on the supervisor stack,
 * calls the C++ dispatcher and restores the context (including sstatus and
 * sepc) for sret.
 */

.equ FRAME_SIZE,    560
.equ FRAME_SP,      16
.equ FRAME_SEPC,    256
.equ FRAME_SSTATUS, 264

.macro ZERO_FP_REGS
    .option push
    .option arch, +d
    li t1, 0
    fmv.d.x f0, t1
    fmv.d.x f1, t1
    fmv.d.x f2, t1
    fmv.d.x f3, t1
    fmv.d.x f4, t1
    fmv.d.x f5, t1
    fmv.d.x f6, t1
    fmv.d.x f7, t1
    fmv.d.x f8, t1
    fmv.d.x f9, t1
    fmv.d.x f10, t1
    fmv.d.x f11, t1
    fmv.d.x f12, t1
    fmv.d.x f13, t1
    fmv.d.x f14, t1
    fmv.d.x f15, t1
    fmv.d.x f16, t1
    fmv.d.x f17, t1
    fmv.d.x f18, t1
    fmv.d.x f19, t1
    fmv.d.x f20, t1
    fmv.d.x f21, t1
    fmv.d.x f22, t1
    fmv.d.x f23, t1
    fmv.d.x f24, t1
    fmv.d.x f25, t1
    fmv.d.x f26, t1
    fmv.d.x f27, t1
    fmv.d.x f28, t1
    fmv.d.x f29, t1
    fmv.d.x f30, t1
    fmv.d.x f31, t1
    fscsr t1
    .option pop
.endm

.macro RESTORE_FP_REGS base
    .option push
    .option arch, +d
    fld f0, 200(\base)
    fld f1, 208(\base)
    fld f2, 216(\base)
    fld f3, 224(\base)
    fld f4, 232(\base)
    fld f5, 240(\base)
    fld f6, 248(\base)
    fld f7, 256(\base)
    fld f8, 264(\base)
    fld f9, 272(\base)
    fld f10, 280(\base)
    fld f11, 288(\base)
    fld f12, 296(\base)
    fld f13, 304(\base)
    fld f14, 312(\base)
    fld f15, 320(\base)
    fld f16, 328(\base)
    fld f17, 336(\base)
    fld f18, 344(\base)
    fld f19, 352(\base)
    fld f20, 360(\base)
    fld f21, 368(\base)
    fld f22, 376(\base)
    fld f23, 384(\base)
    fld f24, 392(\base)
    fld f25, 400(\base)
    fld f26, 408(\base)
    fld f27, 416(\base)
    fld f28, 424(\base)
    fld f29, 432(\base)
    fld f30, 440(\base)
    fld f31, 448(\base)
    ld t1, 456(\base)
    fscsr t1
    .option pop
.endm

.section .vectors, "ax"
.align 4
.global __trap_vector
.type __trap_vector, @function
__trap_vector:
    /* Normalize the stack before touching any general register. */
    csrrw sp, sscratch, sp
    bnez sp, 1f
    csrr sp, sscratch
1:
    addi sp, sp, -FRAME_SIZE
    sd x1, 8(sp)
    sd x3, 24(sp)
    sd x4, 32(sp)
    sd x5, 40(sp)
    sd x6, 48(sp)
    sd x7, 56(sp)
    sd x8, 64(sp)
    sd x9, 72(sp)
    sd x10, 80(sp)
    sd x11, 88(sp)
    sd x12, 96(sp)
    sd x13, 104(sp)
    sd x14, 112(sp)
    sd x15, 120(sp)
    sd x16, 128(sp)
    sd x17, 136(sp)
    sd x18, 144(sp)
    sd x19, 152(sp)
    sd x20, 160(sp)
    sd x21, 168(sp)
    sd x22, 176(sp)
    sd x23, 184(sp)
    sd x24, 192(sp)
    sd x25, 200(sp)
    sd x26, 208(sp)
    sd x27, 216(sp)
    sd x28, 224(sp)
    sd x29, 232(sp)
    sd x30, 240(sp)
    sd x31, 248(sp)

    /* x2 is the interrupted stack pointer: the user sp stashed in sscratch
       for a U-mode trap, the pre-frame sp for an S-mode trap.  t0 is saved
       above, so it may be used freely from here. */
    csrr t0, sstatus
    andi t0, t0, 0x100
    bnez t0, 2f
    /* U-mode trap: x4 above is the user thread pointer, so tp is free to
       take back this hart's per-CPU index, which the last U-mode return
       left in the frame's x0 slot. */
    ld tp, 0(sp)
    csrr t0, sscratch
    j 3f
2:
    addi t0, sp, FRAME_SIZE
3:
    sd t0, FRAME_SP(sp)
    sd zero, 0(sp)
    /* Clear the handoff while in S-mode: a nested trap then sees zero and
       keeps using the current kernel stack instead of the user sp. */
    csrw sscratch, zero

    csrr t0, sepc
    sd t0, FRAME_SEPC(sp)
    csrr t0, sstatus
    sd t0, FRAME_SSTATUS(sp)
    csrr t0, scause
    sd t0, 272(sp)
    csrr t0, stval
    sd t0, 280(sp)

    /* Floating-point state, lazy at frame granularity: only FS == Dirty
       (the user touched FP since the last trap) is saved, then marked
       Clean.  The saved sstatus restores the original FS on return. */
    csrr t0, sstatus
    li t1, 0x6000
    and t0, t0, t1
    li t1, 0x6000
    bne t0, t1, 8f
    .option push
    .option arch, +d
    fsd f0, 288(sp)
    fsd f1, 296(sp)
    fsd f2, 304(sp)
    fsd f3, 312(sp)
    fsd f4, 320(sp)
    fsd f5, 328(sp)
    fsd f6, 336(sp)
    fsd f7, 344(sp)
    fsd f8, 352(sp)
    fsd f9, 360(sp)
    fsd f10, 368(sp)
    fsd f11, 376(sp)
    fsd f12, 384(sp)
    fsd f13, 392(sp)
    fsd f14, 400(sp)
    fsd f15, 408(sp)
    fsd f16, 416(sp)
    fsd f17, 424(sp)
    fsd f18, 432(sp)
    fsd f19, 440(sp)
    fsd f20, 448(sp)
    fsd f21, 456(sp)
    fsd f22, 464(sp)
    fsd f23, 472(sp)
    fsd f24, 480(sp)
    fsd f25, 488(sp)
    fsd f26, 496(sp)
    fsd f27, 504(sp)
    fsd f28, 512(sp)
    fsd f29, 520(sp)
    fsd f30, 528(sp)
    fsd f31, 536(sp)
    frcsr t0
    sd t0, 544(sp)
    .option pop
    li t0, 0x6000
    csrc sstatus, t0
    li t0, 0x4000
    csrs sstatus, t0
8:

    /* The generic kernel copies to/from user memory from the trap handler
       (copy_in/copy_out).  Sv39 requires SUM for S-mode access to U pages;
       the saved sstatus is restored before sret, so this is scoped to the
       handler. */
    li t0, (1 << 18)
    csrs sstatus, t0

    csrr a0, scause
    csrr a1, sepc
    csrr a2, stval
    mv a3, sp
    call riscv64_trap_dispatch

    ld t0, FRAME_SEPC(sp)
    csrw sepc, t0

    /* Prepare the stack handoff for the return: kernel traps leave sscratch
       clear, U-mode traps re-arm it with the kernel stack. */
    ld t0, FRAME_SSTATUS(sp)
    andi t1, t0, 0x100
    bnez t1, 4f
    addi t1, sp, FRAME_SIZE
    csrw sscratch, t1
    /* sret restores the user thread pointer into tp; leave this hart's
       per-CPU index behind for the next U-mode trap entry. */
    sd tp, 0(sp)
    j 5f
4:
    csrw sscratch, zero
5:

    /* Restore or initialize FP state before sret. */
    li t1, 0x6000
    and t2, t0, t1
    li t1, 0x6000
    beq t2, t1, 7f
    li t1, 0x2000
    bne t2, t1, 9f
    li t1, 0x6000
    csrs sstatus, t1
    ZERO_FP_REGS
    j 9f
7:
    .option push
    .option arch, +d
    fld f0, 288(sp)
    fld f1, 296(sp)
    fld f2, 304(sp)
    fld f3, 312(sp)
    fld f4, 320(sp)
    fld f5, 328(sp)
    fld f6, 336(sp)
    fld f7, 344(sp)
    fld f8, 352(sp)
    fld f9, 360(sp)
    fld f10, 368(sp)
    fld f11, 376(sp)
    fld f12, 384(sp)
    fld f13, 392(sp)
    fld f14, 400(sp)
    fld f15, 408(sp)
    fld f16, 416(sp)
    fld f17, 424(sp)
    fld f18, 432(sp)
    fld f19, 440(sp)
    fld f20, 448(sp)
    fld f21, 456(sp)
    fld f22, 464(sp)
    fld f23, 472(sp)
    fld f24, 480(sp)
    fld f25, 488(sp)
    fld f26, 496(sp)
    fld f27, 504(sp)
    fld f28, 512(sp)
    fld f29, 520(sp)
    fld f30, 528(sp)
    fld f31, 536(sp)
    ld t2, 544(sp)
    fscsr t2
    .option pop
9:

    /* Restore the interrupted sstatus (SIE stays closed until sret). */
    li t1, ~0x2
    and t0, t0, t1
    csrw sstatus, t0

    ld x1, 8(sp)
    ld x3, 24(sp)
    /* Kernel returns keep the hart's per-CPU index in tp: the resumed
       thread may have migrated while the trap was handled.  Only U-mode
       returns restore the user thread pointer. */
    andi t1, t0, 0x100
    bnez t1, 6f
    ld x4, 32(sp)
6:
    ld x5, 40(sp)
    ld x6, 48(sp)
    ld x7, 56(sp)
    ld x8, 64(sp)
    ld x9, 72(sp)
    ld x10, 80(sp)
    ld x11, 88(sp)
    ld x12, 96(sp)
    ld x13, 104(sp)
    ld x14, 112(sp)
    ld x15, 120(sp)
    ld x16, 128(sp)
    ld x17, 136(sp)
    ld x18, 144(sp)
    ld x19, 152(sp)
    ld x20, 160(sp)
    ld x21, 168(sp)
    ld x22, 176(sp)
    ld x23, 184(sp)
    ld x24, 192(sp)
    ld x25, 200(sp)
    ld x26, 208(sp)
    ld x27, 216(sp)
    ld x28, 224(sp)
    ld x29, 232(sp)
    ld x30, 240(sp)
    ld x31, 248(sp)
    ld sp, FRAME_SP(sp)
    sret
.size __trap_vector, . - __trap_vector
