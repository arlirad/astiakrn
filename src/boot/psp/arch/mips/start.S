/*
 * PSP entry. The IPL loader (the pre-IPL on hardware, jpcsp's reboot
 * module) has copied the image to 0x88000000 and jumps to _start with
 * interrupts off. a0-a3 are kept for the C stage.
 */

.set noreorder
.set noat
.set mips2

.section .text.boot, "ax", @progbits
.global _start
.type _start, @function
_start:
    move $s0, $a0
    move $s1, $a1
    move $s2, $a2
    move $s3, $a3

    /* Interrupts off, out of exception/error level, normal vectors. */
    mfc0 $t0, $12
    li $t1, ~0x00400007          /* ~(BEV | ERL | EXL | IE) */
    and $t0, $t0, $t1
    mtc0 $t0, $12
    nop
    nop

    lui $sp, %hi(__stack_top)
    addiu $sp, $sp, %lo(__stack_top)
    move $gp, $zero

    lui $t0, %hi(__bss_start)
    addiu $t0, $t0, %lo(__bss_start)
    lui $t1, %hi(__bss_end)
    addiu $t1, $t1, %lo(__bss_end)
1:
    beq $t0, $t1, 2f
    nop
    sw $zero, 0($t0)
    b 1b
    addiu $t0, $t0, 4
2:
    /* EBase (CP0 25) before anything can raise an exception. */
    lui $t0, %hi(__psp_exception_vector)
    addiu $t0, $t0, %lo(__psp_exception_vector)
    mtc0 $t0, $25
    nop
    nop

    move $a0, $s0
    move $a1, $s1
    move $a2, $s2
    move $a3, $s3
    jal astia_psp_early_main
    nop

3:
    b 3b
    nop
.size _start, . - _start
