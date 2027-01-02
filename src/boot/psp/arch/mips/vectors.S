/*
 * The Allegrex exception vector at EBase. All exceptions and interrupts
 * arrive here with EXL set. The bring-up stage has no threads, so every
 * exception runs on one dedicated stack and nesting is not supported.
 *
 * Frame layout (words): 0-30 are $1..$31, 31 hi, 32 lo, 33 epc, 34 status,
 * 35 cause. exception.cpp mirrors it.
 */

.set noreorder
.set noat
.set mips2

#define FRAME_WORDS 36
#define FRAME_SIZE (FRAME_WORDS * 4)

.section .vectors, "ax", @progbits
.align 12
.global __psp_exception_vector
.type __psp_exception_vector, @function
__psp_exception_vector:
    move $k1, $sp
    lui $sp, %hi(astia_psp_exception_stack_top)
    addiu $sp, $sp, %lo(astia_psp_exception_stack_top)
    addiu $sp, $sp, -FRAME_SIZE

    sw $1, 0($sp)
    sw $2, 4($sp)
    sw $3, 8($sp)
    sw $4, 12($sp)
    sw $5, 16($sp)
    sw $6, 20($sp)
    sw $7, 24($sp)
    sw $8, 28($sp)
    sw $9, 32($sp)
    sw $10, 36($sp)
    sw $11, 40($sp)
    sw $12, 44($sp)
    sw $13, 48($sp)
    sw $14, 52($sp)
    sw $15, 56($sp)
    sw $16, 60($sp)
    sw $17, 64($sp)
    sw $18, 68($sp)
    sw $19, 72($sp)
    sw $20, 76($sp)
    sw $21, 80($sp)
    sw $22, 84($sp)
    sw $23, 88($sp)
    sw $24, 92($sp)
    sw $25, 96($sp)
    sw $26, 100($sp)
    sw $27, 104($sp)        /* k1 = interrupted $sp */
    sw $28, 108($sp)
    sw $k1, 112($sp)        /* $29 slot */
    sw $30, 116($sp)
    sw $31, 120($sp)
    mfhi $t0
    sw $t0, 124($sp)
    mflo $t0
    sw $t0, 128($sp)
    mfc0 $t0, $14
    sw $t0, 132($sp)
    mfc0 $t0, $12
    sw $t0, 136($sp)
    mfc0 $t0, $13
    sw $t0, 140($sp)

    move $a0, $sp
    addiu $sp, $sp, -16     /* O32 argument save area */
    jal astia_psp_exception_dispatch
    nop
    addiu $sp, $sp, 16

    lw $t0, 124($sp)
    mthi $t0
    lw $t0, 128($sp)
    mtlo $t0
    lw $t0, 132($sp)
    mtc0 $t0, $14
    lw $t0, 136($sp)
    mtc0 $t0, $12
    nop
    nop

    lw $1, 0($sp)
    lw $2, 4($sp)
    lw $3, 8($sp)
    lw $4, 12($sp)
    lw $5, 16($sp)
    lw $6, 20($sp)
    lw $7, 24($sp)
    lw $8, 28($sp)
    lw $9, 32($sp)
    lw $10, 36($sp)
    lw $11, 40($sp)
    lw $12, 44($sp)
    lw $13, 48($sp)
    lw $14, 52($sp)
    lw $15, 56($sp)
    lw $16, 60($sp)
    lw $17, 64($sp)
    lw $18, 68($sp)
    lw $19, 72($sp)
    lw $20, 76($sp)
    lw $21, 80($sp)
    lw $22, 84($sp)
    lw $23, 88($sp)
    lw $24, 92($sp)
    lw $25, 96($sp)
    lw $28, 108($sp)
    lw $30, 116($sp)
    lw $31, 120($sp)
    lw $sp, 112($sp)
    /* eret is MIPS32; Allegrex implements it. */
    .set push
    .set mips32
    eret
    .set pop
    nop
.size __psp_exception_vector, . - __psp_exception_vector

.section .bss
.align 4
astia_psp_exception_stack:
    .space 0x2000
.global astia_psp_exception_stack_top
astia_psp_exception_stack_top:
