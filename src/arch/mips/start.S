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
#if defined(ASTIA_MIPS_ALLEGREX)
    /* The PSP IPL enters with Status.ERL set, and Allegrex (jpcsp too)
       takes no interrupts while it is. Clear ERL, EXL, IE and BEV. */
    mfc0 $t0, $12
    li $t1, ~0x00400007
    and $t0, $t0, $t1
    mtc0 $t0, $12
#endif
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
    /* Paint the exception-stack guard with a known pattern so an overflow
       off the bottom of the dedicated exception stack fails the handler-exit
       check instead of silently corrupting the .bss below it. */
    lui $t0, %hi(__exception_stack_guard)
    addiu $t0, $t0, %lo(__exception_stack_guard)
    lui $t1, %hi(__exception_stack)
    addiu $t1, $t1, %lo(__exception_stack)
    lui $t2, 0xdead
    ori $t2, $t2, 0xbeef
4:
    beq $t0, $t1, 5f
    nop
    sw $t2, 0($t0)
    addiu $t0, $t0, 4
    b 4b
    nop
5:

    move $a0, $s0
    move $a1, $s1
    move $a2, $s2

    jal astia_mips_early_main
    nop

3:
#if defined(ASTIA_MIPS_ALLEGREX)
    .word 0x70000000 /* halt: Allegrex has no wait */
#else
    wait
#endif
    b 3b
    nop
.size _start, . - _start

.set pop
