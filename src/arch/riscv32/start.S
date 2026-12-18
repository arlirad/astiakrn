/*
 * QEMU virt direct ELF entry for the RISC-V 32-bit early boot stage.
 *
 * QEMU starts OpenSBI, which enters the kernel in S-mode with the RISC-V boot
 * convention: a0 holds the hart id and a1 the flattened device tree address.
 * This entry establishes the stage stack, clears .bss with 32-bit stores, parks
 * every hart but hart 0 and calls the C++ stage entry.  The C++ stage validates
 * the DTB itself instead of trusting the hint.
 */

.section .text.boot, "ax"
.align 4
.global _start
.type _start, @function
_start:
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop

    /* Only the boot hart runs the stage; the rest stay parked. */
    bnez a0, 2f

    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 3f
    sw zero, 0(t0)
    addi t0, t0, 4
    j 1b
3:
    la sp, __stack_top

    /* While normal code runs, sscratch holds the trap stack top. */
    la t0, __trap_stack_top
    csrw sscratch, t0

    call astia_riscv32_early_main
2:
    /* Secondary harts: mask every interrupt source and park. */
    csrw sie, zero
    csrci sstatus, 2
4:
    wfi
    j 4b
.size _start, . - _start
