/*
 * SPARC V9 trap table for the sun4u bring-up port.
 *
 * Every entry is eight instructions (32 bytes); 512 entries therefore span
 * 16 KiB, but TBA holds TBA<63:15>, so the table is 32 KiB aligned and the
 * hardware indexes TL>1 traps at TBA + 0x4000.  Both halves are therefore
 * populated: the first handles TL=1, the second parks any nested trap.  Level-14
 * interrupts are the %tick compare interrupt used by the timer proof; every
 * other TL=1 trap is delegated to the firmware handler.
 *
 * Trap handlers run with alternate globals (or MMU globals for TLB traps) and
 * no usable C environment, so they use only %g registers and the MMU-bypass
 * serial access.
 */

    .section .vectors, "ax"
    .balign 32768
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
    mov   64, %g3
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
    /* TT 0 doubles as a probe pad: start.S calls it so the trap table page
       is resident before the firmware table is replaced. */
    retl
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    .set trap_index, 1
    .rept 0x23
    TRAP_ENTRY delegate_trap
    .endr
    .rept 4
    TRAP_ENTRY clean_window
    .endr
    .rept 0x4e - 0x28
    TRAP_ENTRY delegate_trap
    .endr
    TRAP_ENTRY tick_irq
    .set trap_index, 0x4f
    .rept 0x200 - 0x4f
    TRAP_ENTRY delegate_trap
    .endr

    /*
     * Second half of the TBA region: traps taken at TL>1.  Alternate globals
     * are already in use by the TL=1 handler, so a nested trap cannot safely
     * delegate to firmware or handle a tick; park it with its trap state
     * instead of corrupting the outer handler.
     */
    .set trap_index, 0
    .rept 0x200
    TRAP_ENTRY bad_trap
    .endr

/*
 * Chain to the firmware's own trap table entry for this trap type.  The
 * port owns the trap table but not yet the MMU: OpenBIOS's TLB miss and
 * window handlers keep working, with its TSB and mappings untouched, as long
 * as we enter them in exactly the state a trap delivers.  %g1 carries TT.
 */
delegate_trap:
    /* Trace: 'D' plus the trap type being delegated.  PUTHEX/PUTC use
       %g3-%g7 only, so %g1 (TT) survives. */
    mov   0x44, %g5
    PUTC  %g5
    PUTHEX %g1
    mov   0x20, %g5
    PUTC  %g5
    rdpr  %tpc, %g2
    PUTHEX %g2
    mov   0x20, %g5
    PUTC  %g5

    sethi %hi(firmware_tba), %g2
    or    %g2, %lo(firmware_tba), %g2
    ldx   [%g2], %g2
    sllx  %g1, 5, %g3
    add   %g2, %g3, %g3
    jmp   %g3
    nop

/*
 * Probe pad on the handler page: start.S calls it so the page holding the
 * miss/clean-window handlers is resident before TBA switches over.
 */
    .globl astia_sparc64_handlers_probe
astia_sparc64_handlers_probe:
    retl
    nop

/*
 * Clean-window trap (TT 0x24..0x27): SAVE found no clean window.  Zero the
 * registers of the window being allocated and account it in CLEANWIN, then
 * retry the SAVE.
 */
clean_window:
    rdpr  %cleanwin, %g1
    add   %g1, 1, %g1
    wrpr  %g1, 0x0, %cleanwin
    clr   %o0
    clr   %o1
    clr   %o2
    clr   %o3
    clr   %o4
    clr   %o5
    clr   %o6
    clr   %o7
    clr   %l0
    clr   %l1
    clr   %l2
    clr   %l3
    clr   %l4
    clr   %l5
    clr   %l6
    clr   %l7
    retry

/*
 * Fast TLB miss handlers.  The hardware has already loaded the Tag Access
 * register with the missing VA and context; the TSB pointer register holds
 * the address of the matching TTE tag.  Two ways are checked: way 0 at the
 * hardware pointer, way 1 one TSB-register-size (32 KiB) above it.
 *
 * These run with MMU globals and must never fault themselves: the code page,
 * the TSB and the console are locked in the TLB by the port.
 */
    .globl astia_sparc64_miss_handlers_start
astia_sparc64_miss_handlers_start:
fast_instruction_miss:
    mov   0x48, %g5             ! 'H'
    PUTC  %g5
    ldxa  [%g0] 0x51, %g2        ! I-TSB 8K pointer
    PUTHEX %g2
    ld    [%g2], %g2
    PUTHEX %g2
    ldxa  [%g0] 0x50, %g2        ! I Tag Target
    PUTHEX %g2
    mov   0xd, %g5
    PUTC  %g5
    mov   0xa, %g5
    PUTC  %g5

    ldxa  [%g0] 0x51, %g2        ! I-TSB 8K pointer
    ldxa  [%g0] 0x50, %g3        ! I Tag Target
    ld    [%g2], %g4
    xor   %g3, %g4, %g4
    brz   %g4, 1f
    nop
    add   %g2, 0x8000, %g2
    ld    [%g2], %g4
    xor   %g3, %g4, %g4
    brnz  %g4, bad_trap
    nop
1:
    ld    [%g2 + 8], %g5
    stxa  %g5, [%g0] 0x54       ! I-TLB Data In
    membar #Sync
    retry

fast_data_miss:
    ldxa  [%g0] 0x59, %g2        ! D-TSB 8K pointer
    ldxa  [%g0] 0x58, %g3        ! D Tag Target
    ld    [%g2], %g4
    xor   %g3, %g4, %g4
    brz   %g4, 1f
    nop
    add   %g2, 0x8000, %g2
    ld    [%g2], %g4
    xor   %g3, %g4, %g4
    brnz  %g4, bad_trap
    nop
1:
    ld    [%g2 + 8], %g5
    stxa  %g5, [%g0] 0x5c       ! D-TLB Data In
    membar #Sync
    retry

    .globl astia_sparc64_miss_handlers_end
astia_sparc64_miss_handlers_end:

/*
 * Unhandled trap: print TT, TPC, TNPC and TSTATE compactly, then park.
 */
    .globl bad_trap
bad_trap:
    wr    %g0, 0x15, %asi
    mov   %g1, %g2

    mov   0x54, %g5        ! 'T'
    PUTC  %g5
    mov   0x3a, %g5        ! ':'
    PUTC  %g5
    PUTHEX %g2

    rdpr  %tpc, %g2
    mov   0x20, %g5
    PUTC  %g5
    PUTHEX %g2

    rdpr  %tnpc, %g2
    mov   0x20, %g5
    PUTC  %g5
    PUTHEX %g2

    rdpr  %tstate, %g2
    mov   0x20, %g5
    PUTC  %g5
    PUTHEX %g2

    mov   0xd, %g5
    PUTC  %g5
    mov   0xa, %g5
    PUTC  %g5

    /* Record the trap for a debugger; the handler parks right after. */
    sethi %hi(bad_trap_count), %g2
    or    %g2, %lo(bad_trap_count), %g2
    ldx   [%g2], %g3
    add   %g3, 1, %g3
    stx   %g3, [%g2]

park:
    ba    park
    nop

/*
 * Level-14 interrupt (%tick compare or another softint source): clear the
 * TICK_INT and softint-14 pending bits, count the tick, and re-arm the
 * compare with the configured interval.
 *
 * This runs at TL=1 only (the TBA second half parks nested traps).  V9 does
 * not rotate CWP on a trap, so %l0-%l7 belong to the interrupted window and
 * must not be touched; %g1-%g7 are the alternate globals, which the hardware
 * swaps back on retry, so they need no saving either.
 */
tick_irq:
    mov   1, %g2
    wr    %g2, 0, %clear_softint
    sllx  %g2, 14, %g2
    wr    %g2, 0, %clear_softint

    sethi %hi(timer_ticks), %g2
    or    %g2, %lo(timer_ticks), %g2
    ldx   [%g2], %g3
    add   %g3, 1, %g3
    stx   %g3, [%g2]

    /* Re-arm one interval from now.  %tick<63> is NPT and
       %tick_cmpr<63> is INT_DIS, so the value is masked to 63 bits. */
    sethi %hi(timer_interval), %g4
    or    %g4, %lo(timer_interval), %g4
    ldx   [%g4], %g5
    rd    %tick, %g6
    add   %g6, %g5, %g6
    sllx  %g6, 1, %g6
    srlx  %g6, 1, %g6
    wr    %g6, %tick_cmpr

    retry

    .section .rodata, "a"
hex_digits:
    .asciz "0123456789abcdef"

    .section .data, "aw"
    .balign 8
    .globl firmware_tba
firmware_tba:
    .xword 0
    .globl timer_ticks
timer_ticks:
    .xword 0
    .globl timer_interval
timer_interval:
    .xword 1000000
    .globl bad_trap_count
bad_trap_count:
    .xword 0
    .globl tick_trace_count
tick_trace_count:
    .xword 0

    .section .note.GNU-stack, "", @progbits
