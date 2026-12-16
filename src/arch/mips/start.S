/*
 * MIPS32 big-endian early entry for the QEMU `malta` bring-up image.
 *
 * QEMU loads the ELF segments and enters the image at its virtual entry point
 * in the unmapped KSEG0 window.  The firmware passes argc/argv/envp in the
 * O32 argument registers; this entry preserves them across the .bss clear,
 * establishes the stage stack and $gp, and enters the C++ stage once.
 */

.set noreorder
.set noat
.set push
.set mips32r2

.section .text.boot, "ax", @progbits
.global _start
.type _start, @function
_start:
    move $s0, $a0
    move $s1, $a1
    move $s2, $a2

    lui $sp, %hi(__stack_top)
    addiu $sp, $sp, %lo(__stack_top)
    lui $gp, %hi(__global_pointer)
    addiu $gp, $gp, %lo(__global_pointer)

    lui $t0, %hi(__bss_start)
    addiu $t0, $t0, %lo(__bss_start)
    lui $t1, %hi(__bss_end)
    addiu $t1, $t1, %lo(__bss_end)

1:
    beq $t0, $t1, 2f
    nop
    sw $zero, 0($t0)
    addiu $t0, $t0, 4
    b 1b
    nop

2:
    move $a0, $s0
    move $a1, $s1
    move $a2, $s2

    jal astia_mips_early_main
    nop

3:
    wait
    b 3b
    nop
.size _start, . - _start

.org 0x180

.set pop
