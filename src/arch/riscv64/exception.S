/*
 * RISC-V 64-bit supervisor trap vector and entry stub.
 *
 * stvec is programmed in direct mode: every trap enters __trap_vector with
 * sepc, scause and stval describing the interrupted context.  A trap from
 * U-mode arrives with the user stack pointer in sp, so the kernel stack is
 * taken from sscratch (set by the user-entry bootstrap) and the user sp is
 * stashed back there for the return path.  The stub saves the full integer
 * register file on the supervisor stack, calls the C++ dispatcher and
 * restores the context for sret.
 */

.equ FRAME_SIZE,  288
.equ FRAME_SP,    16
.equ FRAME_SEPC,  256
.equ FRAME_SSTATUS, 264

.section .vectors, "ax"
.align 4
.global __trap_vector
.type __trap_vector, @function
__trap_vector:
    /* Trap from U-mode? sstatus.SPP is clear there. */
    csrr t0, sstatus
    andi t0, t0, 0x100
    bnez t0, 1f
    csrrw sp, sscratch, sp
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
    sd zero, 0(sp)

    /* x2 is the interrupted stack pointer: the user sp stashed in sscratch
       for a U-mode trap, the pre-frame sp for an S-mode trap. */
    csrr t0, sstatus
    andi t0, t0, 0x100
    bnez t0, 2f
    csrr t0, sscratch
    j 3f
2:
    addi t0, sp, FRAME_SIZE
3:
    sd t0, FRAME_SP(sp)

    csrr t0, sepc
    sd t0, FRAME_SEPC(sp)
    csrr t0, sstatus
    sd t0, FRAME_SSTATUS(sp)
    csrr t0, scause
    sd t0, 272(sp)
    csrr t0, stval
    sd t0, 280(sp)

    csrr a0, scause
    csrr a1, sepc
    csrr a2, stval
    mv a3, sp
    call riscv64_trap_dispatch

    ld t0, FRAME_SEPC(sp)
    csrw sepc, t0

    /* Returning to U-mode re-arms sscratch with the kernel stack for the next
       trap; the interrupted sp comes back from the frame either way. */
    ld t0, FRAME_SSTATUS(sp)
    andi t0, t0, 0x100
    bnez t0, 4f
    addi t0, sp, FRAME_SIZE
    csrw sscratch, t0
4:

    ld x1, 8(sp)
    ld x3, 24(sp)
    ld x4, 32(sp)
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
