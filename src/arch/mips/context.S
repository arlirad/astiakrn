/*
 * MIPS32 O32 cooperative context switch.
 *
 * The C++ side owns the context layout (src/arch/mips/context.hpp):
 *
 *   0x00 s0   0x04 s1   0x08 s2   0x0c s3
 *   0x10 s4   0x14 s5   0x18 s6   0x1c s7
 *   0x20 fp   0x24 sp   0x28 ra   0x2c gp
 *   0x30 hi   0x34 lo
 *
 * On entry a0 is the outgoing context and a1 the incoming one.  The switch
 * returns through the restored $ra, exactly like a normal call.
 */

.set push
.set noreorder
.set noat
.set mips32r2

/* Boot markers go to the Malta FPGA UART. Allegrex has no such device, so
   there they land in a scratch word and uart_hex prints nothing (it would
   spin on the missing UART's status register). */
#if defined(ASTIA_MIPS_ALLEGREX)
.macro debug_uart_base reg
    la \reg, astia_mips_debug_sink
.endm

.macro uart_hex reg
.endm
#else
.macro debug_uart_base reg
    li \reg, 0xbf000900
.endm

.macro uart_hex reg
    debug_uart_base $t0
    move $t1, \reg
    li $t2, 8
1:
    srl $t3, $t1, 28
    sll $t1, $t1, 4
    sltiu $t4, $t3, 10
    bnez $t4, 2f
    addiu $t4, $t3, 55
    b 3f
    nop
2:
    addiu $t4, $t3, 48
3:
    lw $t5, 40($t0)
    andi $t5, $t5, 0x20
    beqz $t5, 3b
    nop
    sw $t4, 0($t0)
    addiu $t2, $t2, -1
    bnez $t2, 1b
    nop
.endm
#endif

.equ CONTEXT_S0, 0x00
.equ CONTEXT_S1, 0x04
.equ CONTEXT_S2, 0x08
.equ CONTEXT_S3, 0x0c
.equ CONTEXT_S4, 0x10
.equ CONTEXT_S5, 0x14
.equ CONTEXT_S6, 0x18
.equ CONTEXT_S7, 0x1c
.equ CONTEXT_FP, 0x20
.equ CONTEXT_SP, 0x24
.equ CONTEXT_RA, 0x28
.equ CONTEXT_GP, 0x2c
.equ CONTEXT_HI, 0x30
.equ CONTEXT_LO, 0x34
.equ CONTEXT_TRAP_DEPTH, 0x3c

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
    /* Trap depth travels with the thread: park this thread's depth in its
       context and resume the next thread's. */
    la $t0, astia_mips_trap_depth
    lw $t1, 0($t0)
    sw $t1, CONTEXT_TRAP_DEPTH($a0)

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
    la $t2, astia_mips_switch_target
    li $t3, 0xfeedc001
    sw $t3, 0($t2)
    sw $k0, 4($t2)
    lw $t3, CONTEXT_RA($k0)
    sw $t3, 8($t2)
    debug_uart_base $t1
    li $t2, 0x52
    sw $t2, 0($t1)
    lw $t0, CONTEXT_SP($k0)
    move $sp, $t0
    lw $t0, CONTEXT_HI($a1)
    mthi $t0
    lw $t0, CONTEXT_LO($a1)
    mtlo $t0
    lw $gp, CONTEXT_GP($a1)
    la $t0, astia_mips_trap_depth
    lw $t1, CONTEXT_TRAP_DEPTH($a1)
    sw $t1, 0($t0)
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
    la $t0, astia_mips_bootstrap_entered
    li $t1, 0xfeedb007
    sw $t1, 0($t0)
    debug_uart_base $t0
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
    debug_uart_base $t0
    li $t1, 0x46
    sw $t1, 0($t0)
    li $t1, 0x53
    sw $t1, 0($t0)
    uart_hex $s0
    li $t1, 0x2f
    sw $t1, 0($t0)
    uart_hex $sp
    li $t1, 0x2f
    sw $t1, 0($t0)
    uart_hex $fp
    li $t1, 0x0a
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
    /* EXL stays set while KSU=user is programmed: the CPU remains in kernel
       mode until eret clears EXL atomically.  Setting KSU with EXL=0 here
       would fetch the next KSEG0 instruction in user mode. */
    ori $t0, $t0, 0x13
    /* CU1: user code may use the FPU (init is built against the FPU).  The
       FP context is not switched yet - tracked for M2b follow-up. */
    lui $t1, 0x2000
    or $t0, $t0, $t1
    mtc0 $t0, $12, 0
    ehb
    mtc0 $s0, $14, 0
    ehb
    la $t2, astia_mips_eret_snapshot
    li $t3, 0xfeedface
    sw $t3, 0($t2)
    sw $s0, 4($t2)
    sw $s1, 8($t2)
    sw $s2, 12($t2)
    sw $s3, 16($t2)
    sw $t0, 20($t2)
    debug_uart_base $t0
    li $t1, 0x47
    sw $t1, 0($t0)
    move $a0, $s2
    move $a1, $s3
    move $sp, $s1
    eret
    nop
.size astia_mips_user_bootstrap, . - astia_mips_user_bootstrap

/*
 * First entry of a forked user context.  context_prepare_fork staged the O32
 * user image (src/arch/mips/port.cpp user_image) near the top of this kernel
 * stack and set s0 to its base.  Restore the image and eret to user mode.
 *
 * The image fields are u64 slots but O32 registers are 32-bit: the low word
 * of a slot at offset O is at O+4 on big-endian Malta and at O on
 * little-endian Allegrex.
 */
#if defined(__MIPSEL__)
.equ IMAGE_LOW, 0
#else
.equ IMAGE_LOW, 4
#endif
.equ IMAGE_V0, 0x08 + IMAGE_LOW
.equ IMAGE_V1, 0x10 + IMAGE_LOW
.equ IMAGE_A0, 0x18 + IMAGE_LOW
.equ IMAGE_A1, 0x20 + IMAGE_LOW
.equ IMAGE_A2, 0x28 + IMAGE_LOW
.equ IMAGE_A3, 0x30 + IMAGE_LOW
.equ IMAGE_EPC, 0x48 + IMAGE_LOW
.equ IMAGE_STATUS, 0x50 + IMAGE_LOW
.equ IMAGE_SP, 0x58 + IMAGE_LOW
.equ IMAGE_S0, 0x60 + IMAGE_LOW
.equ IMAGE_S1, 0x68 + IMAGE_LOW
.equ IMAGE_S2, 0x70 + IMAGE_LOW
.equ IMAGE_S3, 0x78 + IMAGE_LOW
.equ IMAGE_S4, 0x80 + IMAGE_LOW
.equ IMAGE_S5, 0x88 + IMAGE_LOW
.equ IMAGE_S6, 0x90 + IMAGE_LOW
.equ IMAGE_S7, 0x98 + IMAGE_LOW
.equ IMAGE_FP, 0xa0 + IMAGE_LOW
.equ IMAGE_RA, 0xa8 + IMAGE_LOW
.equ IMAGE_GP, 0xb0 + IMAGE_LOW
.equ IMAGE_HI, 0xb8 + IMAGE_LOW
.equ IMAGE_LO, 0xc0 + IMAGE_LOW
.equ IMAGE_AT, 0xc8 + IMAGE_LOW
.equ IMAGE_T0, 0xd0 + IMAGE_LOW
.equ IMAGE_T1, 0xd8 + IMAGE_LOW
.equ IMAGE_T2, 0xe0 + IMAGE_LOW
.equ IMAGE_T3, 0xe8 + IMAGE_LOW
.equ IMAGE_T4, 0xf0 + IMAGE_LOW
.equ IMAGE_T5, 0xf8 + IMAGE_LOW
.equ IMAGE_T6, 0x100 + IMAGE_LOW
.equ IMAGE_T7, 0x108 + IMAGE_LOW
.equ IMAGE_T8, 0x110 + IMAGE_LOW
.equ IMAGE_T9, 0x118 + IMAGE_LOW

.align 2
.global astia_mips_user_fork_bootstrap
.type astia_mips_user_fork_bootstrap, @function
astia_mips_user_fork_bootstrap:
    move $k0, $s0
    /* EPC and Status first; EXL stays set in the image status, so the CPU
       stays in kernel mode until eret. */
    lw $k1, IMAGE_EPC($k0)
    mtc0 $k1, $14, 0
    ehb
    lw $k1, IMAGE_STATUS($k0)
    mtc0 $k1, $12, 0
    ehb
    lw $k1, IMAGE_HI($k0)
    mthi $k1
    lw $k1, IMAGE_LO($k0)
    mtlo $k1
    lw $v0, IMAGE_V0($k0)
    lw $v1, IMAGE_V1($k0)
    lw $a0, IMAGE_A0($k0)
    lw $a1, IMAGE_A1($k0)
    lw $a2, IMAGE_A2($k0)
    lw $a3, IMAGE_A3($k0)
    lw $s0, IMAGE_S0($k0)
    lw $s1, IMAGE_S1($k0)
    lw $s2, IMAGE_S2($k0)
    lw $s3, IMAGE_S3($k0)
    lw $s4, IMAGE_S4($k0)
    lw $s5, IMAGE_S5($k0)
    lw $s6, IMAGE_S6($k0)
    lw $s7, IMAGE_S7($k0)
    lw $fp, IMAGE_FP($k0)
    lw $ra, IMAGE_RA($k0)
    lw $gp, IMAGE_GP($k0)
    lw $t0, IMAGE_T0($k0)
    lw $t1, IMAGE_T1($k0)
    lw $t2, IMAGE_T2($k0)
    lw $t3, IMAGE_T3($k0)
    lw $t4, IMAGE_T4($k0)
    lw $t5, IMAGE_T5($k0)
    lw $t6, IMAGE_T6($k0)
    lw $t7, IMAGE_T7($k0)
    lw $t8, IMAGE_T8($k0)
    lw $t9, IMAGE_T9($k0)
    lw $at, IMAGE_AT($k0)
    lw $sp, IMAGE_SP($k0)
    eret
    nop
.size astia_mips_user_fork_bootstrap, . - astia_mips_user_fork_bootstrap

.equ USER_HANDOFF_S0, 0
.equ USER_HANDOFF_S1, 4
.equ USER_HANDOFF_S2, 8
.equ USER_HANDOFF_S3, 12
.equ USER_HANDOFF_S4, 16
.equ USER_HANDOFF_S5, 20
.equ USER_HANDOFF_S6, 24
.equ USER_HANDOFF_S7, 28

.set pop

#if defined(ASTIA_MIPS_ALLEGREX)
.section .bss, "aw", @nobits
.align 2
astia_mips_debug_sink:
    .space 4
#endif
