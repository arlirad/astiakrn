/*
 * QEMU Malta MIPS64 early boot entry.
 *
 * QEMU's Malta bootloader loads the ELF through the KSEG0 translation and
 * jumps to the entry point with a0-a3 holding the YAMON argument convention
 * (argc, argv, envp, memory size).  The CPU can enter with Status.BEV=1 (boot
 * exception vectors in flash) and Status.ERL set, so the first job is to
 * install EBase and clear the boot mode bits before any exception can occur.
 * QEMU clears ERL for -kernel images, but firmware does not have to.
 */

    .section .text.boot, "ax"
    .set noreorder
    .globl _start
    .ent _start
_start:
    /* Exception vectors first: EBase is 4 KiB aligned by the linker.
       EBase (CP0 15, select 1) is a MIPS64r2 register; the smoke script pins
       -cpu MIPS64R2-generic because a MIPS64r1 core such as 20Kc takes a
       reserved-instruction exception on this write. */
    dla     $t0, __vector_table
    mtc0    $t0, $15, 1
    ehb

    /* Kernel mode, no ERL/BEV, interrupts masked. */
    mtc0    $zero, $12
    ehb

    dla     $sp, __stack_top

    /* Clear .bss with 8-byte stores; the linker aligns it to 16. */
    dla     $t0, __bss_start
    dla     $t1, __bss_end
1:
    daddiu  $t0, $t0, 8
    bgeu    $t0, $t1, 2f
    sd      $zero, -8($t0)
    b       1b
    nop
2:
    jal     astia_mips64_early_main
    nop

    /* The stage never returns; park the CPU if it does. */
3:
    wait
    b       3b
    nop
    .end _start
