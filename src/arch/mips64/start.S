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

    /* Kernel mode, no ERL/BEV, interrupts masked - but keep the
       address-size bits (KX/SX/UX) the CPU came up with: clearing them
       forces 32-bit compatibility mode and a later port that needs
       64-bit kernel addresses would lose them. */
    mfc0    $t0, $12
    li      $t1, 0x00400005      /* BEV | ERL | IE */
    not     $t1, $t1
    and     $t0, $t0, $t1
    mtc0    $t0, $12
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
    /* Run C++ static constructors (.init_array) before any C++ code. */
    /* Constructors may clobber every caller-saved register, including the
       loader's a0-a3 arguments: stage them in callee-saved registers. */
    move    $s3, $4
    move    $s4, $5
    move    $s5, $6
    move    $s6, $7
    dla     $s0, __init_array_start
    dla     $s1, __init_array_end
3:
    beq     $s0, $s1, 4f
    nop
    ld      $s2, 0($s0)
    jalr    $s2
    nop
    daddiu  $s0, $s0, 8
    b       3b
    nop
4:
    move    $4, $s3
    move    $5, $s4
    move    $6, $s5
    move    $7, $s6
    jal     astia_mips64_early_main
    nop

    /* The stage never returns; park the CPU if it does. */
3:
    wait
    b       3b
    nop
    .end _start
