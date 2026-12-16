/*
 * SPARC V9 trap table for the sun4u bring-up port.
 *
 * Every entry is eight instructions (32 bytes); 512 entries therefore span
 * 16 KiB and the table must be 16 KiB aligned (TBA<63:14>).  Level-14
 * interrupts are the %tick compare interrupt used by the timer proof; every
 * other trap records its trap type, prints a compact marker and parks.
 *
 * Trap handlers run with alternate globals (or MMU globals for TLB traps) and
 * no usable C environment, so they use only %g registers and the MMU-bypass
 * serial access.
 */

    .section .vectors, "ax"
    .balign 16384
    .globl astia_sparc64_trap_table
astia_sparc64_trap_table:

    .macro PUTC reg
    /* 0x1fe020003f8 = (0x1fe02000 << 12) | 0x3f8 */
    sethi %hi(0x1fe02000), %g6
    sllx  %g6, 12, %g6
    or    %g6, 0x3f8, %g6
1\@:
    lduba [%g6 + 5] %asi, %g7
    andcc %g7, 0x20, %g0
    bz    1\@b
    nop
    stba  \reg, [%g6] %asi
    .endm

    .macro PUTHEX reg
    mov   12, %g3
    sethi %hi(hex_digits), %g4
    or    %g4, %lo(hex_digits), %g4
1\@:
    sub   %g3, 4, %g3
    srlx  \reg, %g3, %g5
    and   %g5, 0xf, %g5
    ldub  [%g4 + %g5], %g5
    PUTC  %g5
    brgz  %g3, 1\@b
    nop
    .endm

    .macro TRAP_ENTRY handler
    ba    \handler
    mov   trap_index, %g1
    nop
    nop
    nop
    nop
    nop
    nop
    .set  trap_index, trap_index + 1
    .endm

    .set trap_index, 0
    .rept 0x4e
    TRAP_ENTRY bad_trap
    .endr
    TRAP_ENTRY tick_irq
    .set trap_index, 0x4f
    .rept 0x200 - 0x4f
    TRAP_ENTRY bad_trap
    .endr

/*
 * A trap the port does not handle: remember the trap type in %g2 (the
 * handlers are not allowed to rely on any other register), bump the counter
 * and print "TRAP:<tt>" before parking.
 */
bad_trap:
    wr    %g0, 0x15, %asi
    mov   %g1, %g2

    mov   0x54, %g5        ! 'T'
    PUTC  %g5
    mov   0x3a, %g5        ! ':'
    PUTC  %g5
    PUTHEX %g2

    mov   0xd, %g5
    PUTC  %g5
    mov   0xa, %g5
    PUTC  %g5

    sethi %hi(bad_trap_count), %g4
    or    %g4, %lo(bad_trap_count), %g4
    ldx   [%g4], %g5
    add   %g5, 1, %g5
    stx   %g5, [%g4]

park:
    ba    park
    nop

/*
 * Level-14 interrupt (%tick compare or another softint source): clear the
 * TICK_INT and softint-14 pending bits, count the tick, and re-arm the
 * compare with the configured interval.
 */
tick_irq:
    wr    %g0, 0x15, %asi
    mov   1, %g2
    wr    %g2, 0, %clear_softint
    sllx  %g2, 14, %g2
    wr    %g2, 0, %clear_softint

    sethi %hi(timer_ticks), %g2
    or    %g2, %lo(timer_ticks), %g2
    ldx   [%g2], %g3
    add   %g3, 1, %g3
    stx   %g3, [%g2]

    sethi %hi(timer_interval), %g4
    or    %g4, %lo(timer_interval), %g4
    ldx   [%g4], %g5
    rd    %tick, %g6
    add   %g6, %g5, %g6
    wr    %g6, %tick_cmpr

    retry

    .section .rodata, "a"
hex_digits:
    .asciz "0123456789abcdef"

    .section .data, "aw"
    .balign 8
    .globl timer_ticks
timer_ticks:
    .xword 0
    .globl timer_interval
timer_interval:
    .xword 1000000
    .globl bad_trap_count
bad_trap_count:
    .xword 0
