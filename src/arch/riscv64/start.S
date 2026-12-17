/*
 * QEMU virt direct ELF entry for the RISC-V 64-bit early boot stage.
 *
 * QEMU starts OpenSBI, which enters the kernel in S-mode with the RISC-V boot
 * convention: a0 holds the hart id and a1 the flattened device tree address.
 * This entry establishes the stage stack, clears .bss, parks every hart but
 * hart 0 and calls the C++ stage entry.  The C++ stage validates the DTB itself
 * instead of trusting the hint.
 */

.section .text.boot, "ax"
.align 4
.global _start
.type _start, @function
_start:
    csrw sscratch, zero
    /* Per-CPU identity: in S-mode tp holds this hart's index (the hart id
       on this platform), read back by arch::cpu::current_index(). */
    mv tp, a0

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
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
3:
    la sp, __stack_top
    call astia_riscv64_early_main
2:
    wfi
    j 2b
.size _start, . - _start
