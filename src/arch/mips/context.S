/*
 * MIPS32 O32 cooperative context switch.
 *
 * The C++ side owns the context layout (src/arch/mips/context.hpp):
 *
 *   0x00 s0   0x08 s1   0x10 s2   0x18 s3
 *   0x20 s4   0x28 s5   0x30 s6   0x38 s7
 *   0x40 fp   0x48 sp   0x50 ra   0x58 gp
 *   0x60 hi   0x68 lo
 *
 * On entry a0 is the outgoing context and a1 the incoming one.  The switch
 * returns through the restored $ra, exactly like a normal call.
 */

.set push
.set noreorder
.set noat
.set mips32r2

.equ CONTEXT_S0, 0x00
.equ CONTEXT_S1, 0x08
.equ CONTEXT_S2, 0x10
.equ CONTEXT_S3, 0x18
.equ CONTEXT_S4, 0x20
.equ CONTEXT_S5, 0x28
.equ CONTEXT_S6, 0x30
.equ CONTEXT_S7, 0x38
.equ CONTEXT_FP, 0x40
.equ CONTEXT_SP, 0x48
.equ CONTEXT_RA, 0x50
.equ CONTEXT_GP, 0x58
.equ CONTEXT_HI, 0x60
.equ CONTEXT_LO, 0x68

.section .text
.align 2
.global context_switch
.type context_switch, @function
context_switch:
    sw $s0, CONTEXT_S0($a0)
    sw $s1, CONTEXT_S1($a0)
    sw $s2, CONTEXT_S2($a0)
    sw $s3, CONTEXT_S3($a0)
    sw $s4, CONTEXT_S4($a0)
    sw $s5, CONTEXT_S5($a0)
    sw $s6, CONTEXT_S6($a0)
    sw $s7, CONTEXT_S7($a0)
    sw $fp, CONTEXT_FP($a0)
    sw $sp, CONTEXT_SP($a0)
    sw $ra, CONTEXT_RA($a0)
    sw $gp, CONTEXT_GP($a0)
    mfhi $t0
    sw $t0, CONTEXT_HI($a0)
    mflo $t0
    sw $t0, CONTEXT_LO($a0)

    lw $s0, CONTEXT_S0($a1)
    lw $s1, CONTEXT_S1($a1)
    lw $s2, CONTEXT_S2($a1)
    lw $s3, CONTEXT_S3($a1)
    lw $s4, CONTEXT_S4($a1)
    lw $s5, CONTEXT_S5($a1)
    lw $s6, CONTEXT_S6($a1)
    lw $s7, CONTEXT_S7($a1)
    lw $fp, CONTEXT_FP($a1)
    lw $t0, CONTEXT_SP($a1)
    move $k0, $a1
    li $t1, 0xbf000900
    li $t2, 0x52
    sw $t2, 0($t1)
    lw $t0, CONTEXT_SP($k0)
    move $sp, $t0
    lw $t0, CONTEXT_HI($a1)
    mthi $t0
    lw $t0, CONTEXT_LO($a1)
    mtlo $t0
    lw $gp, CONTEXT_GP($a1)
    lw $ra, CONTEXT_RA($k0)
    jr $ra
    nop
.size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in s0 and the argument in s1; the C++ start hook receives
 * the argument and may publish per-thread state before calling the entry.
 */
.align 2
.global astia_mips_context_bootstrap
.type astia_mips_context_bootstrap, @function
astia_mips_context_bootstrap:
    move $a0, $s1
    jalr $s0
    nop
    jal astia_mips_context_returned
    nop
1:
    b 1b
    nop
.size astia_mips_context_bootstrap, . - astia_mips_context_bootstrap

/*
 * First entry of a fresh O32 user context.  s0..s5 contain the user entry,
 * user stack, a0, a1, the per-thread kernel stack, and CP0 UserLocal value.
 * The call publishes the stack and the direct UART marker while still in
 * kernel mode.  The final status word returns with KSU=user, EXL/ERL/BEV
 * clear, and interrupts enabled.
 */
.align 2
.global astia_mips_user_bootstrap
.type astia_mips_user_bootstrap, @function
astia_mips_user_bootstrap:
    li $t0, 0xbf000900
    li $t1, 0x42
    sw $t1, 0($t0)
    addiu $sp, $sp, -32
    li $t1, 0x43
    sw $t1, 0($t0)
    sw $s0, 0($sp)
    sw $s1, 4($sp)
    sw $s2, 8($sp)
    sw $s3, 12($sp)
    sw $s4, 16($sp)
    sw $s5, 20($sp)
    sw $s6, 24($sp)
    sw $s7, 28($sp)
    move $a0, $sp
    jal astia_mips_user_entry_prepare
    nop
    li $t0, 0xbf000900
    li $t1, 0x46
    sw $t1, 0($t0)
    lw $s0, 0($sp)
    lw $s1, 4($sp)
    lw $s2, 8($sp)
    lw $s3, 12($sp)
    lw $s4, 16($sp)
    lw $s5, 20($sp)
    lw $s6, 24($sp)
    lw $s7, 28($sp)
    addiu $sp, $sp, 32
    mfc0 $t0, $12, 0
    li $t1, 0x0040001e
    nor $t1, $t1, $zero
    and $t0, $t0, $t1
    ori $t0, $t0, 0x11
    mtc0 $t0, $12, 0
    ehb
    mtc0 $s0, $14, 0
    ehb
    li $t0, 0xbf000900
    li $t1, 0x47
    sw $t1, 0($t0)
    move $a0, $s2
    move $a1, $s3
    move $sp, $s1
    eret
    nop
.size astia_mips_user_bootstrap, . - astia_mips_user_bootstrap

.equ USER_HANDOFF_S0, 0
.equ USER_HANDOFF_S1, 4
.equ USER_HANDOFF_S2, 8
.equ USER_HANDOFF_S3, 12
.equ USER_HANDOFF_S4, 16
.equ USER_HANDOFF_S5, 20
.equ USER_HANDOFF_S6, 24
.equ USER_HANDOFF_S7, 28

.set pop
