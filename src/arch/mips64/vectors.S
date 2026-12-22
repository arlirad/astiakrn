/*
 * MIPS64 exception vector table and entries.
 *
 * With Status.BEV=0 the CPU vectors through EBase, which points at a dedicated
 * page (the shared linker script aligns .vectors to 4 KiB):
 *
 *   +0x000 TLB refill      +0x080 XTLB refill    +0x100 cache error
 *   +0x180 general exception                      +0x200 special interrupt
 *
 * The frame is saved on the interrupted thread's own kernel stack, never in a
 * shared static area: a timer interrupt may context-switch inside the handler,
 * and a later exception on another thread must not overwrite a frame that is
 * still live.  Entering from user mode (Status.KSU != 0) switches to the
 * thread's kernel stack top published by the scheduler through
 * cpu::set_kernel_stack(); with none published the dedicated exception stack
 * is the fallback.
 *
 * TLB refill enters with Status.EXL clear, so its entry raises EXL before
 * touching anything else.  The entry code stays in .vectors because the
 * PC-relative branches cannot reach .text in a full-size image.
 *
 * A fault taken inside the C handler itself re-enters this vector and
 * overwrites the live frame (the handler runs with EXL clear): such kernel
 * faults are fatal and end in the halt path, they are never recovered.
 *
 * Registers are named numerically: the o32 aliases $t4-$t7 do not exist under
 * the n64 ABI.
 */

    .set noreorder
    .set noat

#if defined(ASTIA_MIPS64_SYSCALL_CANARY)
    /* Pattern shared with exception.cpp's frame verification. */
    #include "syscall_canary.h"
#endif

    .equ FRAME_AT,      0
    .equ FRAME_V0,      8
    .equ FRAME_V1,      16
    .equ FRAME_A0,      24
    .equ FRAME_A1,      32
    .equ FRAME_A2,      40
    .equ FRAME_A3,      48
    .equ FRAME_T0,      56
    .equ FRAME_T1,      64
    .equ FRAME_T2,      72
    .equ FRAME_T3,      80
    .equ FRAME_T4,      88
    .equ FRAME_T5,      96
    .equ FRAME_T6,      104
    .equ FRAME_T7,      112
    .equ FRAME_S0,      120
    .equ FRAME_S1,      128
    .equ FRAME_S2,      136
    .equ FRAME_S3,      144
    .equ FRAME_S4,      152
    .equ FRAME_S5,      160
    .equ FRAME_S6,      168
    .equ FRAME_S7,      176
    .equ FRAME_T8,      184
    .equ FRAME_T9,      192
    .equ FRAME_FP,      200
    .equ FRAME_RA,      208
    .equ FRAME_EPC,     216
    .equ FRAME_CAUSE,   224
    .equ FRAME_STATUS,  232
    .equ FRAME_SP,      240
    .equ FRAME_HI,      248
    .equ FRAME_LO,      256
    /* CP0 UserLocal ($4 sel 2), the user TLS thread pointer.  It must travel
       with the frame: a parked syscall coroutine can be resumed on another
       thread's kernel stack, and the ERET at the end of leave_frame would
       otherwise return to user with that thread's UserLocal. */
    .equ FRAME_USERLOCAL, 264
    /* $gp and the CP1 register file are the same class of state: the kernel
       keeps its own $gp in a resumed coroutine and context_switch swaps CP1
       per thread, so neither is guaranteed to describe the interrupted user
       context when leave_frame runs.  Carry both in the frame and put them
       back before ERET. */
    .equ FRAME_GP,      272
    .equ FRAME_FCSR,    280
    .equ FRAME_F0,      288
    .equ FRAME_SIZE,    544

    /*
     * Reserve the frame on the right stack and save every register the
     * interrupted context can observe.  k0 holds the interrupted SP and k1
     * is scratch; neither is part of the saved context.
     */
    .macro enter_frame
    move    $26, $29                /* k0 = interrupted SP */
    mfc0    $27, $12                /* k1 = Status */
    andi    $27, $27, 0x18          /* KSU: 0 = kernel mode */
    beq     $27, $zero, 1f
    nop
    /* KSU can still name the user context during a nested exception, so
       only switch when the interrupted SP is really in USEG (< 2 GiB). */
    dsrl    $27, $29, 31
    bnez    $27, 1f
    nop
    dla     $27, astia_mips64_kernel_stack_top
    ld      $29, 0($27)
    bnez    $29, 1f
    nop
    dla     $29, mips64_exception_stack_top
1:
    daddiu  $29, $29, -FRAME_SIZE
#if defined(ASTIA_MIPS64_SYSCALL_CANARY)
    /* Paint the whole frame before anything is saved.  The C side then
       reports the first word still holding the pattern, i.e. the first
       slot this save sequence forgot to write. */
    lui     $27, 0xdead
    ori     $27, $27, 0xbeef
    dsll    $27, $27, 16
    ori     $27, $27, 0xcafe
    dsll    $27, $27, 16
    ori     $27, $27, 0xf00d
    .set    canary_at, 0
    .rept   35
    sd      $27, canary_at($29)
    .set    canary_at, canary_at + 8
    .endr
#endif
    sd      $1, FRAME_AT($29)
    sd      $2, FRAME_V0($29)
    sd      $3, FRAME_V1($29)
    sd      $4, FRAME_A0($29)
    sd      $5, FRAME_A1($29)
    sd      $6, FRAME_A2($29)
    sd      $7, FRAME_A3($29)
    sd      $8, FRAME_T0($29)
    sd      $9, FRAME_T1($29)
    sd      $10, FRAME_T2($29)
    sd      $11, FRAME_T3($29)
    sd      $12, FRAME_T4($29)
    sd      $13, FRAME_T5($29)
    sd      $14, FRAME_T6($29)
    sd      $15, FRAME_T7($29)
    sd      $16, FRAME_S0($29)
    sd      $17, FRAME_S1($29)
    sd      $18, FRAME_S2($29)
    sd      $19, FRAME_S3($29)
    sd      $20, FRAME_S4($29)
    sd      $21, FRAME_S5($29)
    sd      $22, FRAME_S6($29)
    sd      $23, FRAME_S7($29)
    sd      $24, FRAME_T8($29)
    sd      $25, FRAME_T9($29)
    sd      $30, FRAME_FP($29)
    sd      $31, FRAME_RA($29)
    sd      $26, FRAME_SP($29)
    sd      $28, FRAME_GP($29)
    mfhi    $27
    sd      $27, FRAME_HI($29)
    mflo    $27
    sd      $27, FRAME_LO($29)
    /* UserLocal is not banked by the exception entry: save the interrupted
       thread's TLS pointer so leave_frame can put it back on return. */
    mfc0    $27, $4, 2
    sd      $27, FRAME_USERLOCAL($29)
    /* CP1 is not banked either: a parked coroutine can complete on another
       thread's context, whose CP1 context_switch restored from that thread.
       Save the interrupted user register file (and FCSR) in the frame.
       CU1 is opened only around the transfers; Status goes back afterwards. */
    dla     $27, astia_mips64_fpu_present
    lw      $27, 0($27)
    beqz    $27, 2f
    nop
    mfc0    $27, $12
    lui     $26, 0x2000
    or      $26, $27, $26
    mtc0    $26, $12
    ehb
    .set    hardfloat
    .set    fp=64
    sdc1    $f0,  FRAME_F0+0x00($29)
    sdc1    $f1,  FRAME_F0+0x08($29)
    sdc1    $f2,  FRAME_F0+0x10($29)
    sdc1    $f3,  FRAME_F0+0x18($29)
    sdc1    $f4,  FRAME_F0+0x20($29)
    sdc1    $f5,  FRAME_F0+0x28($29)
    sdc1    $f6,  FRAME_F0+0x30($29)
    sdc1    $f7,  FRAME_F0+0x38($29)
    sdc1    $f8,  FRAME_F0+0x40($29)
    sdc1    $f9,  FRAME_F0+0x48($29)
    sdc1    $f10, FRAME_F0+0x50($29)
    sdc1    $f11, FRAME_F0+0x58($29)
    sdc1    $f12, FRAME_F0+0x60($29)
    sdc1    $f13, FRAME_F0+0x68($29)
    sdc1    $f14, FRAME_F0+0x70($29)
    sdc1    $f15, FRAME_F0+0x78($29)
    sdc1    $f16, FRAME_F0+0x80($29)
    sdc1    $f17, FRAME_F0+0x88($29)
    sdc1    $f18, FRAME_F0+0x90($29)
    sdc1    $f19, FRAME_F0+0x98($29)
    sdc1    $f20, FRAME_F0+0xa0($29)
    sdc1    $f21, FRAME_F0+0xa8($29)
    sdc1    $f22, FRAME_F0+0xb0($29)
    sdc1    $f23, FRAME_F0+0xb8($29)
    sdc1    $f24, FRAME_F0+0xc0($29)
    sdc1    $f25, FRAME_F0+0xc8($29)
    sdc1    $f26, FRAME_F0+0xd0($29)
    sdc1    $f27, FRAME_F0+0xd8($29)
    sdc1    $f28, FRAME_F0+0xe0($29)
    sdc1    $f29, FRAME_F0+0xe8($29)
    sdc1    $f30, FRAME_F0+0xf0($29)
    sdc1    $f31, FRAME_F0+0xf8($29)
    cfc1    $26, $31
    sw      $26, FRAME_FCSR($29)
    .set    softfloat
    mtc0    $27, $12
    ehb
2:
    /* The C entry reads EPC/Cause/Status back out of the frame: a syscall
       handler advances EPC and may rewrite it for signal delivery, and the
       delay-slot resume depends on Cause.BD.  Save them here or the mirror
       reads stale stack memory. */
    mfc0    $27, $14
    sd      $27, FRAME_EPC($29)
    mfc0    $27, $13
    sd      $27, FRAME_CAUSE($29)
    mfc0    $27, $12
    sd      $27, FRAME_STATUS($29)
    .endm

    .macro restore_frame
    ld      $2, FRAME_V0($29)
    ld      $3, FRAME_V1($29)
    ld      $4, FRAME_A0($29)
    ld      $5, FRAME_A1($29)
    ld      $6, FRAME_A2($29)
    ld      $7, FRAME_A3($29)
    ld      $8, FRAME_T0($29)
    ld      $9, FRAME_T1($29)
    ld      $10, FRAME_T2($29)
    ld      $11, FRAME_T3($29)
    ld      $12, FRAME_T4($29)
    ld      $13, FRAME_T5($29)
    ld      $14, FRAME_T6($29)
    ld      $15, FRAME_T7($29)
    ld      $16, FRAME_S0($29)
    ld      $17, FRAME_S1($29)
    ld      $18, FRAME_S2($29)
    ld      $19, FRAME_S3($29)
    ld      $20, FRAME_S4($29)
    ld      $21, FRAME_S5($29)
    ld      $22, FRAME_S6($29)
    ld      $23, FRAME_S7($29)
    ld      $24, FRAME_T8($29)
    ld      $25, FRAME_T9($29)
    ld      $30, FRAME_FP($29)
    ld      $31, FRAME_RA($29)
    ld      $1, FRAME_AT($29)
    ld      $28, FRAME_GP($29)
    ld      $27, FRAME_HI($29)
    mthi    $27
    ld      $27, FRAME_LO($29)
    mtlo    $27
    ld      $29, FRAME_SP($29)
    .endm

    /*
     * Run the kernel C handler with EXL clear and KSU=kernel.  With EXL set
     * (the hardware state on entry) a nested exception does not update EPC,
     * so its return would ERET to the stale user EPC and resume user code
     * with the kernel registers and stack.  Clearing EXL gives the nested
     * exception a valid EPC - the faulting kernel PC - to return to.  KSU is
     * cleared too: with EXL clear, KSU decides the CPU mode.  Interrupts
     * stay masked, as they were under EXL.
     */
    .macro enter_kernel_mode
    mfc0    $27, $12
    andi    $27, $27, 0xffe4
    mtc0    $27, $12
    ehb
    .endm

    /*
     * Return through this frame.  ERET reads CP0 EPC/Status, which a nested
     * exception or a context switch inside the handler may have replaced,
     * so reload the pair this frame saved before restoring the registers.
     */
    .macro leave_frame
    /* CP1 belongs to the thread this frame interrupted, not to the context
       that happens to be running now: context_switch swaps the whole CP1
       register file per thread, and a parked coroutine resumed on another
       kernel stack would otherwise ERET into user with the resumer's FP
       state.  Put the frame's register file back before ERET, opening CU1
       only around the transfers. */
    dla     $27, astia_mips64_fpu_present
    lw      $27, 0($27)
    beqz    $27, 3f
    nop
    mfc0    $27, $12
    lui     $26, 0x2000
    or      $26, $27, $26
    mtc0    $26, $12
    ehb
    .set    hardfloat
    .set    fp=64
    ldc1    $f0,  FRAME_F0+0x00($29)
    ldc1    $f1,  FRAME_F0+0x08($29)
    ldc1    $f2,  FRAME_F0+0x10($29)
    ldc1    $f3,  FRAME_F0+0x18($29)
    ldc1    $f4,  FRAME_F0+0x20($29)
    ldc1    $f5,  FRAME_F0+0x28($29)
    ldc1    $f6,  FRAME_F0+0x30($29)
    ldc1    $f7,  FRAME_F0+0x38($29)
    ldc1    $f8,  FRAME_F0+0x40($29)
    ldc1    $f9,  FRAME_F0+0x48($29)
    ldc1    $f10, FRAME_F0+0x50($29)
    ldc1    $f11, FRAME_F0+0x58($29)
    ldc1    $f12, FRAME_F0+0x60($29)
    ldc1    $f13, FRAME_F0+0x68($29)
    ldc1    $f14, FRAME_F0+0x70($29)
    ldc1    $f15, FRAME_F0+0x78($29)
    ldc1    $f16, FRAME_F0+0x80($29)
    ldc1    $f17, FRAME_F0+0x88($29)
    ldc1    $f18, FRAME_F0+0x90($29)
    ldc1    $f19, FRAME_F0+0x98($29)
    ldc1    $f20, FRAME_F0+0xa0($29)
    ldc1    $f21, FRAME_F0+0xa8($29)
    ldc1    $f22, FRAME_F0+0xb0($29)
    ldc1    $f23, FRAME_F0+0xb8($29)
    ldc1    $f24, FRAME_F0+0xc0($29)
    ldc1    $f25, FRAME_F0+0xc8($29)
    ldc1    $f26, FRAME_F0+0xd0($29)
    ldc1    $f27, FRAME_F0+0xd8($29)
    ldc1    $f28, FRAME_F0+0xe0($29)
    ldc1    $f29, FRAME_F0+0xe8($29)
    ldc1    $f30, FRAME_F0+0xf0($29)
    ldc1    $f31, FRAME_F0+0xf8($29)
    lw      $26, FRAME_FCSR($29)
    ctc1    $26, $31
    .set    softfloat
    mtc0    $27, $12
    ehb
3:
    /* UserLocal belongs to the thread this frame interrupted too.  Put the
       frame's value back before ERET. */
    ld      $27, FRAME_USERLOCAL($29)
    mtc0    $27, $4, 2
    ehb
    ld      $27, FRAME_EPC($29)
    dmtc0   $27, $14
    ld      $27, FRAME_STATUS($29)
    mtc0    $27, $12
    ehb
    restore_frame
    eret
    .endm

    .section .bss
    .balign 16
mips64_exception_stack:
    .space  16384
mips64_exception_stack_top:

    .section .vectors, "ax"
    .balign 4096
    .globl  __vector_table
__vector_table:
    b       mips64_tlb_refill_entry
    nop

    .org    __vector_table + 0x080
    b       mips64_tlb_refill_entry
    nop

    .org    __vector_table + 0x100
    b       mips64_exception_general
    nop

    .org    __vector_table + 0x180
    b       mips64_exception_general
    nop

    .org    __vector_table + 0x200
    b       mips64_exception_general
    nop

    .type   mips64_tlb_refill_entry, @function
mips64_tlb_refill_entry:
    /* Refill enters with EXL=0: raise it before anything else so no
       interrupt can nest while the frame is being built. */
    mfc0    $27, $12
    ori     $27, $27, 0x2
    mtc0    $27, $12
    ehb

    enter_frame
    enter_kernel_mode

    jal     astia_mips64_tlb_refill
    move    $4, $29            /* frame base, in the delay slot */

    leave_frame
    .size   mips64_tlb_refill_entry, . - mips64_tlb_refill_entry

    .type   mips64_exception_general, @function
mips64_exception_general:
    enter_frame
    enter_kernel_mode

    /* int astia_mips64_exception_entry(u32 cause, u64 epc, u32 status,
       u64 sysnum, u64 argument) - the last two are only meaningful for a
       syscall exception and are saved registers, so clobbering t0/t1 here
       is safe. */
    move    $7, $2
    move    $8, $4
    move    $9, $29
    mfc0    $4, $13
    dmfc0   $5, $14
    mfc0    $6, $12
    jal     astia_mips64_exception_entry
    nop

    beq     $2, $zero, mips64_exception_halt
    nop

    leave_frame

mips64_exception_halt:
    wait
    b       mips64_exception_halt
    nop
    .size   mips64_exception_general, . - mips64_exception_general
