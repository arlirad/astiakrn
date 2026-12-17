/*
 * RISC-V 64-bit supervisor trap vector and entry stub.
 *
 * stvec is programmed in direct mode.  sscratch is the stack handoff:
 * while running in U-mode it holds the kernel stack top, while in S-mode
 * it is zero.  The entry swaps sp with sscratch without clobbering any
 * general register: from U-mode sp becomes the kernel stack and sscratch
 * the user sp; from S-mode the swap yields zero and is undone.
 *
 * The stub saves the full integer register file on the supervisor stack,
 * calls the C++ dispatcher and restores the context (including sstatus and
 * sepc) for sret.
 */

.equ FRAME_SIZE,    288
.equ FRAME_SP,      16
.equ FRAME_SEPC,    256
.equ FRAME_SSTATUS, 264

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
    sd zero, 0(sp)

    /* x2 is the interrupted stack pointer: the user sp stashed in sscratch
       for a U-mode trap, the pre-frame sp for an S-mode trap.  t0 is saved
       above, so it may be used freely from here. */
    csrr t0, sstatus
    andi t0, t0, 0x100
    bnez t0, 2f
    csrr t0, sscratch
    j 3f
2:
    addi t0, sp, FRAME_SIZE
3:
    sd t0, FRAME_SP(sp)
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
    j 5f
4:
    csrw sscratch, zero
5:

    /* Restore the interrupted sstatus (SIE stays closed until sret). */
    li t1, ~0x2
    and t0, t0, t1
    csrw sstatus, t0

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
