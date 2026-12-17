/*
 * MIPS64 exception vector table and entries.
 *
 * With Status.BEV=0 the CPU vectors through EBase, which points at a dedicated
 * page (the shared linker script aligns .vectors to 4 KiB):
 *
 *   +0x000 TLB refill      +0x080 XTLB refill    +0x100 cache error
 *   +0x180 general exception                      +0x200 special interrupt
 *
 * TLB refill enters with Status.EXL clear (that is what makes the fast path
 * possible), so its entry raises EXL itself, switches to a dedicated
 * exception stack and only then calls C.  The general entry already has EXL
 * set and keeps the interrupted stack pointer.
 *
 * Every register the interrupted context can observe is saved in one static
 * frame; EXL keeps the entries from nesting.  The entry code stays in
 * .vectors because the PC-relative branches cannot reach .text in a full-size
 * image.
 *
 * Registers are named numerically: the o32 aliases $t4-$t7 do not exist under
 * the n64 ABI.
 */

    .set noreorder
    .set noat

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
    .equ FRAME_SIZE,    256

    .macro save_context
    dla     $26, mips64_exception_frame
    sd      $2, FRAME_V0($26)
    sd      $3, FRAME_V1($26)
    sd      $4, FRAME_A0($26)
    sd      $5, FRAME_A1($26)
    sd      $6, FRAME_A2($26)
    sd      $7, FRAME_A3($26)
    sd      $8, FRAME_T0($26)
    sd      $9, FRAME_T1($26)
    sd      $10, FRAME_T2($26)
    sd      $11, FRAME_T3($26)
    sd      $12, FRAME_T4($26)
    sd      $13, FRAME_T5($26)
    sd      $14, FRAME_T6($26)
    sd      $15, FRAME_T7($26)
    sd      $16, FRAME_S0($26)
    sd      $17, FRAME_S1($26)
    sd      $18, FRAME_S2($26)
    sd      $19, FRAME_S3($26)
    sd      $20, FRAME_S4($26)
    sd      $21, FRAME_S5($26)
    sd      $22, FRAME_S6($26)
    sd      $23, FRAME_S7($26)
    sd      $24, FRAME_T8($26)
    sd      $25, FRAME_T9($26)
    sd      $30, FRAME_FP($26)
    sd      $31, FRAME_RA($26)
    sd      $29, FRAME_SP($26)
    dmfc0   $27, $14
    sd      $27, FRAME_EPC($26)
    mfc0    $27, $13
    sd      $27, FRAME_CAUSE($26)
    mfc0    $27, $12
    sd      $27, FRAME_STATUS($26)
    sd      $1, FRAME_AT($26)
    .endm

    .macro restore_context
    dla     $26, mips64_exception_frame
    ld      $2, FRAME_V0($26)
    ld      $3, FRAME_V1($26)
    ld      $4, FRAME_A0($26)
    ld      $5, FRAME_A1($26)
    ld      $6, FRAME_A2($26)
    ld      $7, FRAME_A3($26)
    ld      $8, FRAME_T0($26)
    ld      $9, FRAME_T1($26)
    ld      $10, FRAME_T2($26)
    ld      $11, FRAME_T3($26)
    ld      $12, FRAME_T4($26)
    ld      $13, FRAME_T5($26)
    ld      $14, FRAME_T6($26)
    ld      $15, FRAME_T7($26)
    ld      $16, FRAME_S0($26)
    ld      $17, FRAME_S1($26)
    ld      $18, FRAME_S2($26)
    ld      $19, FRAME_S3($26)
    ld      $20, FRAME_S4($26)
    ld      $21, FRAME_S5($26)
    ld      $22, FRAME_S6($26)
    ld      $23, FRAME_S7($26)
    ld      $24, FRAME_T8($26)
    ld      $25, FRAME_T9($26)
    ld      $30, FRAME_FP($26)
    ld      $31, FRAME_RA($26)
    ld      $1, FRAME_AT($26)
    ld      $29, FRAME_SP($26)
    .endm

    .section .bss
    .balign 16
mips64_exception_stack:
    .space  16384
mips64_exception_stack_top:

mips64_exception_frame:
    .space  FRAME_SIZE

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
    save_context

    /* Refill enters with EXL=0; raise it before using the static frame. */
    mfc0    $8, $12
    ori     $8, $8, 0x2
    mtc0    $8, $12
    ehb
    dla     $29, mips64_exception_stack_top
    jal     astia_mips64_tlb_refill
    nop

    restore_context
    eret
    .size   mips64_tlb_refill_entry, . - mips64_tlb_refill_entry

    .type   mips64_exception_general, @function
mips64_exception_general:
    save_context

    /* int astia_mips64_exception_entry(u32 cause, u64 epc, u32 status) */
    mfc0    $4, $13
    dmfc0   $5, $14
    mfc0    $6, $12
    jal     astia_mips64_exception_entry
    nop

    beq     $2, $zero, mips64_exception_halt
    nop

    restore_context
    eret

mips64_exception_halt:
    wait
    b       mips64_exception_halt
    nop
    .size   mips64_exception_general, . - mips64_exception_general
