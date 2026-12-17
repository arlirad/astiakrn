/*
 * RISC-V 32-bit supervisor trap vector and entry stub.
 *
 * stvec is programmed in direct mode: every trap enters __trap_vector with
 * sepc, scause and stval describing the interrupted context.  The stub runs on
 * a dedicated trap stack: sscratch holds its top while normal code runs, and
 * the entry swaps the interrupted stack pointer into sscratch.  A trap taken
 * while one is already being handled parks instead of recursing.
 *
 * Frame layout (144 bytes, 16-byte aligned), all words 32-bit:
 *   0..124  x0..x31 (x2 is the interrupted stack pointer)
 *   128     sepc
 *   132     sstatus
 *   136     scause
 *   140     stval
 */

.section .text.trap, "ax"
.align 4
.global __trap_vector
.type __trap_vector, @function
__trap_vector:
    /* sp <- trap stack top, sscratch <- interrupted sp. */
    csrrw sp, sscratch, sp

    addi sp, sp, -144

    /* Save the scratch registers before using them for the depth guard. */
    sw x5, 20(sp)
    sw x6, 24(sp)

    la t0, __trap_depth
    lw t1, 0(t0)
    bnez t1, 9f

    li t1, 1
    sw t1, 0(t0)

    sw zero, 0(sp)
    sw x1, 4(sp)
    sw x3, 12(sp)
    sw x4, 16(sp)
    sw x7, 28(sp)
    sw x8, 32(sp)
    sw x9, 36(sp)
    sw x10, 40(sp)
    sw x11, 44(sp)
    sw x12, 48(sp)
    sw x13, 52(sp)
    sw x14, 56(sp)
    sw x15, 60(sp)
    sw x16, 64(sp)
    sw x17, 68(sp)
    sw x18, 72(sp)
    sw x19, 76(sp)
    sw x20, 80(sp)
    sw x21, 84(sp)
    sw x22, 88(sp)
    sw x23, 92(sp)
    sw x24, 96(sp)
    sw x25, 100(sp)
    sw x26, 104(sp)
    sw x27, 108(sp)
    sw x28, 112(sp)
    sw x29, 116(sp)
    sw x30, 120(sp)
    sw x31, 124(sp)

    /* x2 is the interrupted stack pointer, parked in sscratch. */
    csrr t0, sscratch
    sw t0, 8(sp)

    csrr t0, sepc
    sw t0, 128(sp)
    csrr t0, sstatus
    sw t0, 132(sp)
    csrr t0, scause
    sw t0, 136(sp)
    csrr t0, stval
    sw t0, 140(sp)

    /* The dispatcher reads user memory directly (copy_in, copy_in_string),
     * which S-mode may only do with sstatus.SUM set.  The interrupted
     * sstatus is restored on the way out, so this never leaks to U-mode. */
    li t0, 0x40000
    csrs sstatus, t0

    csrr a0, scause
    csrr a1, sepc
    csrr a2, stval
    mv a3, sp
    call riscv32_trap_dispatch

    lw t0, 128(sp)
    csrw sepc, t0
    lw t0, 132(sp)
    csrw sstatus, t0

    /* Restore the normal-mode invariant before leaving the trap stack. */
    la t0, __trap_depth
    sw zero, 0(t0)
    la t0, __trap_stack_top
    csrw sscratch, t0

    lw x1, 4(sp)
    lw x3, 12(sp)
    lw x4, 16(sp)
    lw x5, 20(sp)
    lw x6, 24(sp)
    lw x7, 28(sp)
    lw x8, 32(sp)
    lw x9, 36(sp)
    lw x10, 40(sp)
    lw x11, 44(sp)
    lw x12, 48(sp)
    lw x13, 52(sp)
    lw x14, 56(sp)
    lw x15, 60(sp)
    lw x16, 64(sp)
    lw x17, 68(sp)
    lw x18, 72(sp)
    lw x19, 76(sp)
    lw x20, 80(sp)
    lw x21, 84(sp)
    lw x22, 88(sp)
    lw x23, 92(sp)
    lw x24, 96(sp)
    lw x25, 100(sp)
    lw x26, 104(sp)
    lw x27, 108(sp)
    lw x28, 112(sp)
    lw x29, 116(sp)
    lw x30, 120(sp)
    lw x31, 124(sp)
    lw sp, 8(sp)
    sret

9:
    /* A trap while handling one: park instead of recursing. */
    wfi
    j 9b
.size __trap_vector, . - __trap_vector

.section .bss.trap_stack, "aw", @nobits
.align 4
.global __trap_depth
__trap_depth:
    .space 4
.global __trap_stack
__trap_stack:
    .space 16384
.global __trap_stack_top
__trap_stack_top:
