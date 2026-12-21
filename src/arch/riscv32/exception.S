/*
 * RISC-V 32-bit supervisor trap vector and entry stub.
 *
 * stvec is programmed in direct mode: every trap enters __trap_vector with
 * sepc, scause and stval describing the interrupted context.  sscratch is the
 * stack handoff and it is self-describing:
 *
 *   - while normal code runs it holds the stack top the next trap enters on
 *     (the dedicated trap stack at boot, a thread's kernel stack after
 *     astia_riscv32_user_start);
 *   - while a trap handler runs it is zero.
 *
 * The entry swaps sp with sscratch without clobbering a general register.
 * From normal code the swap yields a non-zero sp (the stack top) and parks
 * the interrupted sp in sscratch.  From a handler sscratch is zero, so the
 * swap is undone and the nested trap continues on the interrupted stack
 * instead of recursing onto the trap stack.
 *
 * The exit derives the handoff from the frame it is about to leave: an sret
 * to U-mode re-arms sscratch with the top of the stack the frame is on, an
 * sret to S-mode keeps the handler convention (zero).  No sscratch value is
 * stored in a thread context, so a saved value can never outlive its stack.
 *
 * Frame layout (RISCV32_TRAP_FRAME_BYTES, 16-byte aligned), all words 32-bit:
 *   0..124  x0..x31 (x2 is the interrupted stack pointer)
 *   128     sepc
 *   132     sstatus
 *   136     scause
 *   140     stval
 *
 * Nesting guard: the entry increments the boot hart's nesting counter before
 * the rest of the frame is written and decrements it before sret.  A fault
 * inside a handler re-enters here, so past RISCV32_TRAP_NESTING_CAP the
 * vector prints a diagnostic and halts rather than consuming the interrupted
 * stack without bound.  The overflow path parks stvec first: a fault while
 * reporting cannot recurse.
 */

#include "trap_state.hpp"

.section .text.trap, "ax"
.align 4
.global __trap_vector
.type __trap_vector, @function
__trap_vector:
    /* sp <- next-trap stack top (normal code) or zero (handler);
       sscratch <- interrupted sp. */
    csrrw sp, sscratch, sp

    /* Nested trap: sscratch held zero, so undo the swap and keep the
       interrupted S-mode stack. */
    bnez sp, 1f
    csrrw sp, sscratch, sp
1:
    addi sp, sp, -RISCV32_TRAP_FRAME_BYTES

    /* Save the scratch registers before using them. */
    sw x5, 20(sp)
    sw x6, 24(sp)

    /* Bound trap nesting before writing the rest of the frame: a fault in a
       handler lands here again, and an unbounded count means the interrupted
       stack is being consumed without bound.  x5/x6 are saved above, so they
       are free; x5 is reused for the cap after the counter store. */
    la t0, riscv32_cpus
    lw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
    addi t1, t1, 1
    sw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
    li t0, RISCV32_TRAP_NESTING_CAP
    bgtu t1, t0, .Ltrap_nesting_overflow

    /* x2 is the interrupted stack pointer: parked in sscratch for a
       first-level trap, just above this frame when nested.  sscratch can be
       zero both when nested and when a U-mode thread legally trapped with
       sp == 0, so SPP decides: only an S-mode origin is nested.  Then mark
       the handler context with sscratch = zero. */
    csrr t0, sscratch
    bnez t0, 2f
    csrr t1, sstatus
    andi t1, t1, 0x100
    beqz t1, 2f
    addi t0, sp, RISCV32_TRAP_FRAME_BYTES
2:
    sw t0, 8(sp)
    csrw sscratch, zero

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

    /* Leave this nesting level.  A context switch inside the dispatcher
       re-bases the counter in context.S, so after a resumed trap the count
       can already be zero; clamp instead of wrapping. */
    la t0, riscv32_cpus
    lw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
    beqz t1, 6f
    addi t1, t1, -1
    sw t1, RISCV32_TRAP_NESTING_OFFSET(t0)
6:
    lw t0, 128(sp)
    csrw sepc, t0

    /* Stack handoff for the return: a U-mode trap re-arms sscratch with the
       top of the stack this frame is on, an S-mode trap keeps it zero. */
    lw t0, 132(sp)
    andi t1, t0, 0x100
    bnez t1, 4f
    addi t1, sp, RISCV32_TRAP_FRAME_BYTES
    csrw sscratch, t1
    j 5f
4:
    csrw sscratch, zero
5:
    /* Restore the interrupted sstatus with SIE closed (sret re-opens it from
       SPIE) and without the S-mode-only SUM/MPRV: a crafted sigreturn context
       must not leave either set for supervisor code after the return. */
    andi t0, t0, -3
    li t1, 0x60000
    not t1, t1
    and t0, t0, t1
    csrw sstatus, t0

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

.Ltrap_nesting_overflow:
    /* Park the vector first: if the diagnostic below faults, the halt loop
       handles it instead of recursing through the vector again. */
    la t0, .Ltrap_nesting_halt
    csrw stvec, t0

    /* Polled UART output without touching the stack.  The console base is
       published as data by the platform (riscv32_diagnostic_uart_base, see
       src/plat/virt/arch/riscv32/platform.cpp); a platform with no console sets it
       to zero and the diagnostic is skipped instead of writing to a guessed
       address.  The reference is strong so the archive member is linked. */
    la t0, riscv32_diagnostic_uart_base
    lw t0, 0(t0)
    beqz t0, 8f
    la t1, .Ltrap_nesting_text
7:
    lbu t2, 0(t1)
    beqz t2, 8f
9:
    lbu t3, 5(t0)
    andi t3, t3, 0x20
    beqz t3, 9b
    sb t2, 0(t0)
    addi t1, t1, 1
    j 7b
8:
    /* SRST shutdown, then the legacy shutdown extension. */
    li a7, 0x53525354
    li a6, 0
    li a0, 0
    li a1, 0
    ecall
    li a7, 8
    li a6, 0
    li a0, 0
    ecall

.align 2
.Ltrap_nesting_halt:
    csrw sie, zero
    csrci sstatus, 2
10:
    wfi
    j 10b
.size __trap_vector, . - __trap_vector

.section .rodata
.Ltrap_nesting_text:
    .asciz "riscv32: FATAL: trap nesting overflow, halting\n"

.section .bss.trap_stack, "aw", @nobits
.align 4
.global __trap_stack
__trap_stack:
    .space RISCV32_TRAP_STACK_BYTES
.global __trap_stack_top
__trap_stack_top:
