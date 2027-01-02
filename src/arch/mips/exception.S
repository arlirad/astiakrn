/*
 * MIPS32 exception vector page at EBase (0x80101000).
 *
 *   EBase + 0x000  TLB refill
 *   EBase + 0x180  general exception
 *   EBase + 0x300  frame save/restore and C dispatch (outside the fixed slots)
 *
 * On entry the interrupted context is saved into an exception_frame on the
 * current thread's kernel stack (the dedicated exception stack during early
 * boot), and the C dispatcher runs with that frame pointer.  The dispatcher
 * may update the saved EPC (the syscall probe advances it by four); EPC and
 * Status are reloaded from the frame before eret returns to the interrupted
 * context.
 */

#include "exception.hpp"

.set push
.set noreorder
.set noat
.set mips32r2

.section .vectors, "ax", @progbits
#if defined(ASTIA_MIPS_ALLEGREX)
// This slot is EBase on Allegrex, and EBase drops the low 12 bits.
.balign 4096
#else
.align 2
#endif
.global __mips_tlb_refill_vector
.type __mips_tlb_refill_vector, @function
__mips_tlb_refill_vector:
    /* Refill enters with EXL=0 (unlike the general vector), so mask
       interrupts before the C dispatcher runs.  $k0 is kernel-reserved and
       never allocated by the compiler. */
    mfc0 $k0, $12, 0
    ori $k0, $k0, 0x2
    mtc0 $k0, $12, 0
    ehb
    j __mips_exception_handler
    nop
.size __mips_tlb_refill_vector, . - __mips_tlb_refill_vector

/* General exception vector at EBase + 0x180. */
.org 0x180
.global __mips_exception_vector
.type __mips_exception_vector, @function
__mips_exception_vector:
    /* Keep the entry to a jump: the fixed slots at +0x200 (cache error) and
       +0x280 (special interrupt) follow the general vector. */
    j __mips_exception_handler
    nop
.size __mips_exception_vector, . - __mips_exception_vector

/* Cache error vector at EBase + 0x200.  A cache error is unrecoverable, and
   the general handler reports the exception code and halts; own the slot so
   it can never run through the padding into the frame code below. */
.org 0x200
.global __mips_cache_error_vector
.type __mips_cache_error_vector, @function
__mips_cache_error_vector:
    j __mips_exception_handler
    nop
.size __mips_cache_error_vector, . - __mips_cache_error_vector

/* Special interrupt vector at EBase + 0x280 (Cause.IV).  The port keeps IV
   clear today, but an interrupt delivered here must reach the same handler
   as the general vector rather than the padding. */
.org 0x280
.global __mips_special_interrupt_vector
.type __mips_special_interrupt_vector, @function
__mips_special_interrupt_vector:
    j __mips_exception_handler
    nop
.size __mips_special_interrupt_vector, . - __mips_special_interrupt_vector

/* Frame code after the fixed vector slots, still inside the dedicated page. */
.org 0x300
.global __mips_exception_handler
.type __mips_exception_handler, @function
__mips_exception_handler:
    /* Reentrancy: a nested exception (kernel code already running, EXL set)
       must keep the interrupted $sp, or it overwrites the outer frame.
       astia_mips_trap_depth counts exception levels and travels with the
       thread across context switches (context.S saves/restores it), so a
       non-zero depth means nested - including a nested exception taken while
       handling a USER-origin exception, where EPC is stale (not updated when
       EXL is already set) and KSU still names user mode.  Only a first-level
       exception from user code switches to the thread's kernel stack; $sp is
       user-controlled and never decides.  Early boot (no thread yet) falls
       back to the dedicated exception stack. */
    move $k1, $sp
    lui $k0, %hi(astia_mips_trap_depth)
    lw $k0, %lo(astia_mips_trap_depth)($k0)
    bnez $k0, 8f
    nop
    mfc0 $k0, $12, 0
    andi $k0, $k0, 0x18
    beqz $k0, 8f
    nop
    mfc0 $k0, $14, 0
    srl $k0, $k0, 31
    bnez $k0, 8f
    nop
    lui $k0, %hi(astia_mips_kernel_stack_top)
    lw $k0, %lo(astia_mips_kernel_stack_top)($k0)
    beqz $k0, 7f
    nop
    move $sp, $k0
    b 8f
    nop
7:
    lui $sp, %hi(__exception_stack_top)
    addiu $sp, $sp, %lo(__exception_stack_top)
8:
    addiu $sp, $sp, -EXC_FRAME_SIZE

    sw $k1, EXC_FRAME_SP($sp)
    /* Count this exception level; the matching decrement is on the exit
       path.  $k1 was just saved, so both reserved registers are free. */
    lui $k0, %hi(astia_mips_trap_depth)
    lw $k1, %lo(astia_mips_trap_depth)($k0)
    addiu $k1, $k1, 1
    sw $k1, %lo(astia_mips_trap_depth)($k0)
    sw $at, EXC_FRAME_AT($sp)
    sw $v0, EXC_FRAME_V0($sp)
    sw $v1, EXC_FRAME_V1($sp)
    sw $a0, EXC_FRAME_A0($sp)
    sw $a1, EXC_FRAME_A1($sp)
    sw $a2, EXC_FRAME_A2($sp)
    sw $a3, EXC_FRAME_A3($sp)
    sw $t0, EXC_FRAME_T0($sp)
    sw $t1, EXC_FRAME_T1($sp)
    sw $t2, EXC_FRAME_T2($sp)
    sw $t3, EXC_FRAME_T3($sp)
    sw $t4, EXC_FRAME_T4($sp)
    sw $t5, EXC_FRAME_T5($sp)
    sw $t6, EXC_FRAME_T6($sp)
    sw $t7, EXC_FRAME_T7($sp)
    sw $s0, EXC_FRAME_S0($sp)
    sw $s1, EXC_FRAME_S1($sp)
    sw $s2, EXC_FRAME_S2($sp)
    sw $s3, EXC_FRAME_S3($sp)
    sw $s4, EXC_FRAME_S4($sp)
    sw $s5, EXC_FRAME_S5($sp)
    sw $s6, EXC_FRAME_S6($sp)
    sw $s7, EXC_FRAME_S7($sp)
    sw $t8, EXC_FRAME_T8($sp)
    sw $t9, EXC_FRAME_T9($sp)
    sw $ra, EXC_FRAME_RA($sp)
    sw $fp, EXC_FRAME_FP($sp)
    sw $gp, EXC_FRAME_GP($sp)

    mfhi $k0
    sw $k0, EXC_FRAME_HI($sp)
    mflo $k0
    sw $k0, EXC_FRAME_LO($sp)

    mfc0 $k0, $14, 0
    sw $k0, EXC_FRAME_EPC($sp)
    mfc0 $k0, $13, 0
    sw $k0, EXC_FRAME_CAUSE($sp)
    mfc0 $k0, $12, 0
    sw $k0, EXC_FRAME_STATUS($sp)
    mfc0 $k0, $8, 0
    sw $k0, EXC_FRAME_BADVADDR($sp)

    /* Run the kernel C handler with EXL clear and KSU=kernel.  With EXL set
       (the hardware state on entry) a nested exception does not update EPC,
       so its return would ERET to the stale user EPC and resume user code
       with the kernel registers and stack.  Clearing EXL gives the nested
       exception a valid EPC - the faulting kernel PC - to return to.  KSU is
       cleared too: with EXL clear, KSU decides the CPU mode.  Interrupts
       stay masked, as they were under EXL. */
    mfc0 $k0, $12, 0
    andi $k0, $k0, 0xffe4
    mtc0 $k0, $12, 0
    ehb

    move $a0, $sp
    jal astia_mips_exception_dispatch
    nop

    /* The dedicated exception stack is only used during early boot, but an
       overflow off its bottom would corrupt the .bss below it.  Its bottom
       guard is painted in start.S; verify it on every handler exit. */
    lui $k0, %hi(__exception_stack_guard)
    addiu $k1, $k0, %lo(__exception_stack_guard)
    lui $k0, %hi(__exception_stack)
    addiu $t0, $k0, %lo(__exception_stack)
    lui $t1, 0xdead
    ori $t1, $t1, 0xbeef
9:
    beq $k1, $t0, 11f
    nop
    lw $t2, 0($k1)
    bne $t2, $t1, 10f
    nop
    addiu $k1, $k1, 4
    b 9b
    nop
10:
    jal astia_mips_exception_stack_overflow
    nop
11:

    /* Leave this exception level.  Clamped because context_abandon() may
       have zeroed it for a thread that never resumes. */
    lui $k0, %hi(astia_mips_trap_depth)
    lw $k1, %lo(astia_mips_trap_depth)($k0)
    beqz $k1, 12f
    nop
    addiu $k1, $k1, -1
    sw $k1, %lo(astia_mips_trap_depth)($k0)
12:

    lw $k0, EXC_FRAME_EPC($sp)
    mtc0 $k0, $14, 0
    lw $k0, EXC_FRAME_STATUS($sp)
    mtc0 $k0, $12, 0
    lw $k1, EXC_FRAME_SP($sp)

    lw $k0, EXC_FRAME_LO($sp)
    mtlo $k0
    lw $k0, EXC_FRAME_HI($sp)
    mthi $k0

    lw $at, EXC_FRAME_AT($sp)
    lw $v0, EXC_FRAME_V0($sp)
    lw $v1, EXC_FRAME_V1($sp)
    lw $a0, EXC_FRAME_A0($sp)
    lw $a1, EXC_FRAME_A1($sp)
    lw $a2, EXC_FRAME_A2($sp)
    lw $a3, EXC_FRAME_A3($sp)
    lw $t0, EXC_FRAME_T0($sp)
    lw $t1, EXC_FRAME_T1($sp)
    lw $t2, EXC_FRAME_T2($sp)
    lw $t3, EXC_FRAME_T3($sp)
    lw $t4, EXC_FRAME_T4($sp)
    lw $t5, EXC_FRAME_T5($sp)
    lw $t6, EXC_FRAME_T6($sp)
    lw $t7, EXC_FRAME_T7($sp)
    lw $s0, EXC_FRAME_S0($sp)
    lw $s1, EXC_FRAME_S1($sp)
    lw $s2, EXC_FRAME_S2($sp)
    lw $s3, EXC_FRAME_S3($sp)
    lw $s4, EXC_FRAME_S4($sp)
    lw $s5, EXC_FRAME_S5($sp)
    lw $s6, EXC_FRAME_S6($sp)
    lw $s7, EXC_FRAME_S7($sp)
    lw $t8, EXC_FRAME_T8($sp)
    lw $t9, EXC_FRAME_T9($sp)
    lw $ra, EXC_FRAME_RA($sp)
    lw $fp, EXC_FRAME_FP($sp)
    lw $gp, EXC_FRAME_GP($sp)

    move $sp, $k1
    eret
    nop
.size __mips_exception_handler, . - __mips_exception_handler

.section .bss, "aw", @nobits
.align 4
.global __exception_stack_guard
.type __exception_stack_guard, @object
__exception_stack_guard:
    .space 0x100
.global __exception_stack
.type __exception_stack, @object
__exception_stack:
    .space 0x3f00
.global __exception_stack_top
__exception_stack_top:

/* Top of the running thread's kernel stack, read by the handler above and
   written by arch/mips/port.cpp on every context switch. */
.align 2
.global astia_mips_kernel_stack_top
.type astia_mips_kernel_stack_top, @object
astia_mips_kernel_stack_top:
    .space 4

/* Exception nesting depth of the running execution, saved and restored with
   the thread context (context.S) and maintained by the handler above. */
.align 2
.global astia_mips_trap_depth
.type astia_mips_trap_depth, @object
astia_mips_trap_depth:
    .space 4

.set pop
