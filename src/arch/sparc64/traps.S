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

#include "trap_frame_defs.h"
#include "tsb_defs.h"
#include "window_spill.inc"

    .section .vectors, "ax"
    .balign 32768
    .globl astia_sparc64_trap_table
astia_sparc64_trap_table:

    /* Named labels, not numeric ones: LLVM's integrated assembler resolves
       a forward reference like `2\@f` to the next expansion's label. */
    .macro PUTC reg
    /* 0x1fe020003f8 = (0x1fe02000 << 12) | 0x3f8 */
    sethi %hi(0x1fe02000), %g6
    sllx  %g6, 12, %g6
    or    %g6, 0x3f8, %g6
    wr    %g0, 0x15, %asi
    mov   0x10000, %g4          ! bounded poll: a wedged UART must not wedge
.Lputc_poll\@:                  ! the park path (clobbers %g4)
    lduba [%g6 + 5] %asi, %g7
    andcc %g7, 0x20, %g0
    bnz   .Lputc_done\@
    nop
    subcc %g4, 1, %g4
    bnz   .Lputc_poll\@
    nop
.Lputc_done\@:
    stba  \reg, [%g6] %asi
    .endm

    .macro PUTHEX reg
    mov   64, %g3
.Lputhex_loop\@:
    sub   %g3, 4, %g3
    srlx  \reg, %g3, %g5
    and   %g5, 0xf, %g5
    cmp   %g5, 10
    bl,pn %xcc, .Lputhex_digit\@
    nop
    add   %g5, 0x57, %g5
    ba    .Lputhex_emit\@
    nop
.Lputhex_digit\@:
    add   %g5, 0x30, %g5
.Lputhex_emit\@:
    PUTC  %g5
    brgz  %g3, .Lputhex_loop\@
    nop
    .endm

    /* Walk the register ring back to the window named by `target` (a %g
       register holding a CWP).  An async C door returns without unwinding
       its SAVEs, so the ring can sit in a later window than the trap entered
       in; RESTORE moves the windows the way the hardware does and an
       exhausted ring traps to the fill handler, which refills from the LIFO.
       A direct %cwp write does not achieve this (astiakrn#1114).

       Clobbers %g5 and writes %o0 (RESTORE's destination register). */
    .macro UNWIND_TO target
    rdpr  %cwp, %g5
    cmp   %g5, \target
    be    8\@f
    nop
9\@:
    restore %g0, %g0, %g0
    rdpr  %cwp, %g5
    cmp   %g5, \target
    bne   9\@b
    nop
8\@:
    .endm

    /* Append {kind, cwp, %sp, %i7} of one window spill (kind 0) or fill
       (kind 1) to a ring in .data.  %sp is the window's own stack pointer:
       a fill must read from the same address its spill wrote to.  Bypass
       ASI only; clobbers %g1-%g4 (AG scratch). */
    .macro WINDOW_LOG kind
    sethi %hi(window_log_count), %g1
    or    %g1, %lo(window_log_count), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    ldxa  [%g1] 0x15, %g3
    add   %g3, 1, %g3
    stxa  %g3, [%g1] 0x15
    and   %g3, 0x1f, %g3
    sllx  %g3, 3, %g4           ! index * 9 words
    add   %g3, %g4, %g3
    sllx  %g3, 3, %g3           ! index * 72 bytes
    sethi %hi(window_log), %g1
    or    %g1, %lo(window_log), %g1
    sub   %g1, %g2, %g1
    add   %g1, %g3, %g1
    mov   \kind, %g4
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    rdpr  %cwp, %g4
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %sp, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %i7, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %o7, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %i0, [%g1] 0x15
    add   %g1, 8, %g1
    rdpr  %cansave, %g4
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    rdpr  %canrestore, %g4
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    rdpr  %cleanwin, %g4
    stxa  %g4, [%g1] 0x15
    .endm

    /* %g7 := physical base of the nested-trap scratch area.  At TL=1 the
       alternate globals are scratch, so a handler may reserve it before it
       touches memory; a nested trap can then save them there. */
    .macro SET_NESTED_SCRATCH
    sethi %hi(nested_scratch), %g7
    or    %g7, %lo(nested_scratch), %g7
    sethi %hi(KERNEL_LOAD_DELTA), %g6
    or    %g6, %lo(KERNEL_LOAD_DELTA), %g6
    sub   %g7, %g6, %g7
    .endm

    /* Save/restore the alternate globals of the TL=1 handler through the
       nested scratch area (%g7 base, bypass ASI). */
    .macro SAVE_AG
    stxa  %g1, [%g7] 0x15
    add   %g7, 8, %g1
    stxa  %g2, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g3, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g5, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g6, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g7, [%g1] 0x15
    .endm

    .macro RESTORE_AG
    sethi %hi(nested_scratch), %g1
    or    %g1, %lo(nested_scratch), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    add   %g1, 40, %g7
    ldxa  [%g7] 0x15, %g6
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g5
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g4
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g3
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g2
    add   %g1, 48, %g7
    ldxa  [%g7] 0x15, %g7
    ldxa  [%g1] 0x15, %g1
    .endm

    /* Raw entry for TL>1 miss vectors: no %g register is touched before the
       nested handler saved the alternate globals. */
    .macro NESTED_MISS_ENTRY
    ba    nested_miss
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    .endm

    .macro NESTED_WINDOW_ENTRY handler
    ba    \handler
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    .set  trap_index, trap_index + 1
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

    /* Syscall entry: unlike TRAP_ENTRY it must not write %g1, which carries
       the call number across the ta. */
    .macro SYSCALL_TRAP_ENTRY
    ba    syscall_entry
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    .set  trap_index, trap_index + 1
    .endm

    /* Window spill/fill entries: the handler needs no %g1 trap index. */
    .macro WINDOW_ENTRY handler
    ba    \handler
    nop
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
    .rept 0x60 - 0x4f
    TRAP_ENTRY delegate_trap
    .endr
    /* TT 0x60: TT_IVEC, the Sabre's interrupt vector delivery. */
#ifdef ASTIA_SPARC64_GENERIC
    TRAP_ENTRY ivec_irq
#else
    TRAP_ENTRY delegate_trap
#endif
    .rept 0x64 - 0x61
    TRAP_ENTRY delegate_trap
    .endr
    /* TT 0x64-0x67: instruction MMU miss; 0x68-0x6b: data MMU miss.  They
       stay with the firmware until the port's TSB is active. */
    .rept 4
    TRAP_ENTRY miss_gate
    .endr
    .rept 4
    TRAP_ENTRY miss_gate
    .endr
    .rept 0x80 - 0x6c
    TRAP_ENTRY delegate_trap
    .endr
    /* TT 0x80-0x9f: spill_n_normal (WSTATE.NORMAL selects one of the eight
       128-byte groups).  TT 0xc0-0xdf: fill_n_normal.  The OTHERWIN halves
       park until address spaces exist. */
    .rept 0x20
    WINDOW_ENTRY spill_handler
    .endr
    .rept 0x20
    TRAP_ENTRY c_trap
    .endr
    .rept 0x20
    WINDOW_ENTRY fill_handler
    .endr
    .rept 0x20
    TRAP_ENTRY c_trap
    .endr
    /* TT 0x100-0x1ff: software traps (ta) and reserved.  They complete the
       first 16 KiB so the TL>1 half starts exactly at TBA + 0x4000.
       TT 0x16d (`ta 0x6d`, the Astia syscall vector) is the port's entry. */
    /* Both the port's historical vector (ta 0x6d, TT 0x16d) and the
       userspace ABI's ta 0x10 (TT 0x110) reach the syscall entry. */
    .rept 0x10
    TRAP_ENTRY delegate_trap
    .endr
#ifdef ASTIA_SPARC64_GENERIC
    SYSCALL_TRAP_ENTRY
#else
    TRAP_ENTRY delegate_trap
#endif
    .rept 0x6d - 0x11
    TRAP_ENTRY delegate_trap
    .endr
#ifdef ASTIA_SPARC64_GENERIC
    SYSCALL_TRAP_ENTRY
#else
    TRAP_ENTRY delegate_trap
#endif
    .rept 0x200 - 0x16e
    TRAP_ENTRY delegate_trap
    .endr

    /*
     * Second half of the TBA region: traps taken at TL>1.  Alternate globals
     * are already in use by the TL=1 handler, so a nested trap cannot safely
     * delegate to firmware or handle a tick; park it with its trap state
     * instead of corrupting the outer handler.
     */
    .set trap_index, 0
    .rept 0x64
    TRAP_ENTRY bad_trap
    .endr
    .rept 8
    NESTED_MISS_ENTRY
    .endr
    .set trap_index, 0x6c
    .rept 0x80 - 0x6c
    TRAP_ENTRY bad_trap
    .endr
    .rept 0x20
    NESTED_WINDOW_ENTRY nested_spill
    .endr
    .rept 0x20
    TRAP_ENTRY bad_trap
    .endr
    .rept 0x20
    NESTED_WINDOW_ENTRY nested_fill
    .endr
    .rept 0x20
    TRAP_ENTRY bad_trap
    .endr

/*
 * Chain to the firmware's own trap table entry for this trap type.  The
 * port owns the trap table but not yet the MMU: OpenBIOS's TLB miss and
 * window handlers keep working, with its TSB and mappings untouched, as long
 * as we enter them in exactly the state a trap delivers.  %g1 carries TT.
 */
delegate_trap:
    SET_NESTED_SCRATCH
    /*
     * Only traps taken outside the kernel image are delegated.  OpenBIOS
     * handlers must run with firmware windows and a firmware stack; a trap
     * from kernel code parks instead of entering firmware on our stack.
     */
    rdpr  %tpc, %g2
    sethi %hi(__image_start), %g3
    or    %g3, %lo(__image_start), %g3
    cmp   %g2, %g3
    blu,pn %xcc, 1f
    nop
    sethi %hi(__image_end), %g3
    or    %g3, %lo(__image_end), %g3
    cmp   %g2, %g3
    bgeu,pn %xcc, 1f
    nop
    ba    c_trap
    nop

1:
    /* Firmware mappings remain usable until the port opens its TSB miss gate.
       Delegate outside-image traps during that handoff window; after TSB
       activation, firmware mappings no longer exist and the trap must park. */
    sethi %hi(tsb_ready), %g4
    or    %g4, %lo(tsb_ready), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    ldxa  [%g4] 0x15, %g4
    brz   %g4, delegate_always
    nop
    ba    bad_trap
    nop

/*
 * Window spill (TT 0x80-0x9f).  On a spill trap the hardware CWP points at
 * the window to save and %sp is that window's %o6, so the 64-bit ABI save
 * area [%sp + 2047, %sp + 2175) belongs to it.  Only the target window's
 * windowed registers are touched, %g registers are scratch at TL=1, and no
 * memory besides the save area is read or written, so the handler cannot
 * fault.
 */
spill_handler:
    SET_NESTED_SCRATCH
    WINDOW_LOG 0
    SPILL_PUSH
    sethi %hi(window_spill_count), %g1
    or    %g1, %lo(window_spill_count), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    ldxa  [%g1] 0x15, %g2
    add   %g2, 1, %g2
    stxa  %g2, [%g1] 0x15
    saved
    retry

/* Window fill (TT 0xc0-0xdf): mirror of the spill handler. */
fill_handler:
    SET_NESTED_SCRATCH
    WINDOW_LOG 1
    SPILL_POP
    sethi %hi(window_fill_count), %g1
    or    %g1, %lo(window_fill_count), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    ldxa  [%g1] 0x15, %g2
    add   %g2, 1, %g2
    stxa  %g2, [%g1] 0x15

    WINDOW_LOG 1
    restored
    retry

/*
 * Adopt the register windows after the port's trap table is installed:
 * FLUSHW spills every window except the current one to its own stack (via
 * the handlers above) and leaves the canonical V9 state CANSAVE =
 * NWINDOWS-2, CANRESTORE = 0.  From then on firmware frames live on the
 * firmware stack and delegated handlers can rebuild them by filling.
 */
    .globl astia_sparc64_adopt_windows
astia_sparc64_adopt_windows:
    flushw
    retl
    nop

    .globl astia_sparc64_reset_window_state
astia_sparc64_reset_window_state:
    wrpr  %g0, 0, %otherwin
    wrpr  %g0, 0, %wstate
    retl
    nop

/*
 * Window return probe: build a ta return image with canaries, leak four
 * windows the way an async C door does, unwind back to the entry window,
 * restore the image, and return the mismatch mask (0 = every %o register
 * came back).
 *
 *   %o0 = image buffer (SYSCALL_IMAGE_SIZE bytes)
 *   %o1 = canary base; %oN must read back canary + N
 *
 * Destructive to the window ring and to the AG1 globals by design: it runs
 * at the top level, before anything else owns them.
 */
    .globl astia_sparc64_window_return_probe
astia_sparc64_window_return_probe:
    mov   %o0, %o2
    mov   %o1, %o3
    /* Stash the caller's stack pointer in the image's unused mode slot. */
    stx   %o6, [%o2 + SYSCALL_IMAGE_MODE]
    wrpr  %g0, 1, %tl
    /* From here the AG1 globals are scratch.  %o7 must survive the image
       restore and UNWIND_TO clobbers %g5, so park the return address in an
       unused callee slot of the image itself. */
    mov   %o2, %g7
    mov   %o3, %g6
    stx   %o7, [%g7 + SYSCALL_IMAGE_CALLEE + 0x00]
    stx   %g6, [%g7 + SYSCALL_IMAGE_O + 0x00]
    add   %g6, 1, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O + 0x08]
    add   %g6, 2, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O + 0x10]
    add   %g6, 3, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O + 0x18]
    add   %g6, 4, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O + 0x20]
    add   %g6, 5, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O + 0x28]
    add   %g6, 6, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_SP]
    add   %g6, 7, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_O7]
    sethi %hi(.Lprobe_resume), %g1
    or    %g1, %lo(.Lprobe_resume), %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_TPC]
    add   %g1, 4, %g1
    stx   %g1, [%g7 + SYSCALL_IMAGE_TNPC]
    rdpr  %cwp, %g1
    rdpr  %pstate, %g2
    andn  %g2, 0x7, %g2
    or    %g2, 0x2, %g2
    sllx  %g2, 8, %g2
    or    %g2, %g1, %g2
    stx   %g2, [%g7 + SYSCALL_IMAGE_TSTATE]
    /* Leak ten windows: more than the ring holds, so the LIFO is exercised
       the way an async C door that resumed elsewhere exercises it. */
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    save  %sp, -176, %sp
    /* What a context switch does to the ring: everything but the current
       window goes into the LIFO and the ring becomes canonical. */
    flushw
    ldx   [%g7 + SYSCALL_IMAGE_TSTATE], %g4
    and   %g4, 0x7, %g4
    UNWIND_TO %g4
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x00], %o0
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x08], %o1
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x10], %o2
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x18], %o3
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x20], %o4
    ldx   [%g7 + SYSCALL_IMAGE_O + 0x28], %o5
    ldx   [%g7 + SYSCALL_IMAGE_SP], %o6
    ldx   [%g7 + SYSCALL_IMAGE_O7], %o7
    /* Fold every mismatch into %g2. */
    mov   %g6, %g1
    xor   %o0, %g1, %g2
    add   %g6, 1, %g1
    xor   %o1, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 2, %g1
    xor   %o2, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 3, %g1
    xor   %o3, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 4, %g1
    xor   %o4, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 5, %g1
    xor   %o5, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 6, %g1
    xor   %o6, %g1, %g3
    or    %g2, %g3, %g2
    add   %g6, 7, %g1
    xor   %o7, %g1, %g3
    or    %g2, %g3, %g2
    ldx   [%g7 + SYSCALL_IMAGE_MODE], %o6
    ldx   [%g7 + SYSCALL_IMAGE_CALLEE + 0x00], %o7
    mov   %g2, %o0
    wrpr  %g0, 0, %tl
    retl
    nop
.Lprobe_resume:
    nop

/*
 * Program the I/D TSB registers and open the miss gate.  The caller locks
 * this page in the TLB first, so no instruction fetch can miss between the
 * register writes and the flag store.
 */
    .globl astia_sparc64_activate_tsb
astia_sparc64_activate_tsb:
    mov   0x28, %g1
    stxa  %o0, [%g1] 0x58       ! D-MMU TSB register
    stxa  %o1, [%g1] 0x50       ! I-MMU TSB register
    membar #Sync
    sethi %hi(tsb_ready), %g1
    or    %g1, %lo(tsb_ready), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    mov   1, %g2
    stxa  %g2, [%g1] 0x15
    membar #Sync
    retl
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
    SET_NESTED_SCRATCH
    rdpr  %cleanwin, %g1
    add   %g1, 1, %g1
    wrpr  %g1, 0x0, %cleanwin
    clr   %o0
    clr   %o1
    clr   %o2
    clr   %o3
    clr   %o4
    clr   %o5
    /* %o6 is the window's stack pointer: clearing it makes any later spill
       of this window store to [0 + 0x7ff], which traps unaligned. */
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
 * Miss gate: the port's fast miss handlers may only run once its TSB is the
 * one in the MMU registers.  Until astia_sparc64_activate_tsb sets the flag,
 * a miss is handed straight to the firmware entry.
 */
miss_gate:
    SET_NESTED_SCRATCH
    sethi %hi(tsb_ready), %g4
    or    %g4, %lo(tsb_ready), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    ldxa  [%g4] 0x15, %g4
    brz   %g4, delegate_always
    nop
    and   %g1, 8, %g4
    brz   %g4, fast_instruction_miss
    nop
    ba    fast_data_miss
    nop

/* Chain to the firmware entry for TT (%g1) without the origin check. */
delegate_always:
    sethi %hi(firmware_tba), %g4
    or    %g4, %lo(firmware_tba), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    ldxa  [%g4] 0x15, %g4
    sllx  %g1, 5, %g5
    add   %g4, %g5, %g5
    jmp   %g5
    nop

/*
 * Fast TLB miss handlers.  The hardware has already loaded the Tag Access
 * register with the missing VA and context; the TSB pointer register holds
 * the address of the matching TTE tag.  Two ways are checked: way 0 at the
 * hardware pointer, way 1 one TSB-register-size (32 KiB) above it.
 *
 * These run with MMU globals and must never fault themselves: the code page,
 * the TSB and the console are locked in the TLB by the port.
 */
    /* Capture the failure inputs: miss_debug = {Tag Target, TSB slot,
       TTE, spare}.  Bypass ASI only; %g2-%g6 are scratch here. */
    .macro RECORD_MISS_DEBUG
    sethi %hi(miss_debug), %g4
    or    %g4, %lo(miss_debug), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g6
    or    %g6, %lo(KERNEL_LOAD_DELTA), %g6
    sub   %g4, %g6, %g4
    stxa  %g3, [%g4] 0x15
    add   %g4, 8, %g4
    stxa  %g2, [%g4] 0x15
    add   %g4, 8, %g4
    stxa  %g5, [%g4] 0x15
    .endm

    .globl astia_sparc64_miss_handlers_start
astia_sparc64_miss_handlers_start:
fast_instruction_miss:
    SET_NESTED_SCRATCH
    ldxa  [%g0] 0x51, %g2        ! I-TSB 8K pointer (virtual address)
    ldxa  [%g0] 0x50, %g3        ! I Tag Target
    /* Probe: miss_debug = {%tpc, raw Tag Target, %tl, TT}.  The dispatcher
       prints them and they survive in memory when the handler loops forever;
       TL and TT keep nested entries from being confused with the outer one. */
    rdpr  %tpc, %g4
    rdpr  %tl, %g5
    sllx  %g5, 5, %g5           ! one 32-byte record per trap level
    sethi %hi(miss_debug), %g1
    or    %g1, %lo(miss_debug), %g1
    sub   %g1, %g6, %g1
    add   %g1, %g5, %g1
    stxa  %g4, [%g1] 0x15       ! %tpc
    add   %g1, 8, %g1
    stxa  %g3, [%g1] 0x15       ! raw Tag Target
    add   %g1, 8, %g1
    rdpr  %tl, %g4
    stxa  %g4, [%g1] 0x15       ! %tl
    add   %g1, 8, %g1
    rdpr  %tt, %g4
    stxa  %g4, [%g1] 0x15       ! TT
    sethi %hi(KERNEL_LOAD_DELTA), %g4   ! kernel virtual minus physical
    or    %g4, %lo(KERNEL_LOAD_DELTA), %g4
    sub   %g2, %g4, %g2         ! physical address of the tag
    ldxa  [%g2] 0x15, %g4        ! tag stored in the TSB
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4          ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4          ! Target carries a context in 60:48
    brz   %g4, 1f
    nop
    sethi %hi(TSB_WAY_BYTES), %g4 ! way 1 lives one TSB size above; the
    or    %g4, %lo(TSB_WAY_BYTES), %g4 ! offset needs a register immediate
    add   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4          ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4          ! Target carries a context in 60:48
    brz   %g4, 1f
    nop
    ! Debug: miss_debug = {Tag Target, way1 slot VA}.  The slot contents can
    ! be read back from the monitor at the parked address.
    sethi %hi(miss_debug), %g4
    or    %g4, %lo(miss_debug), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g6
    or    %g6, %lo(KERNEL_LOAD_DELTA), %g6
    sub   %g4, %g6, %g4
    stxa  %g3, [%g4] 0x15
    add   %g4, 8, %g4
    stxa  %g2, [%g4] 0x15
    ba    c_trap
    nop
1:
    add   %g2, 8, %g2
    ldxa  [%g2] 0x15, %g5
    brlz,pn %g5, 2f            ! V is bit 63: only a valid TTE is installed
    nop
    RECORD_MISS_DEBUG
    ba    c_trap
    nop
2:
    or    %g5, 1, %g5          ! G: handler entries must match every context
    stxa  %g5, [%g0] 0x54       ! I-TLB Data In
    membar #Sync
    retry

fast_data_miss:
    SET_NESTED_SCRATCH
    ldxa  [%g0] 0x59, %g2        ! D-TSB 8K pointer (virtual address)
    ldxa  [%g0] 0x58, %g3        ! D Tag Target
    sethi %hi(KERNEL_LOAD_DELTA), %g4   ! kernel virtual minus physical
    or    %g4, %lo(KERNEL_LOAD_DELTA), %g4
    sub   %g2, %g4, %g2         ! physical address of the tag
    ldxa  [%g2] 0x15, %g4        ! tag stored in the TSB
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4          ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4          ! Target carries a context in 60:48
    brz   %g4, 1f
    nop
    sethi %hi(TSB_WAY_BYTES), %g4 ! way 1 lives one TSB size above; the
    or    %g4, %lo(TSB_WAY_BYTES), %g4 ! offset needs a register immediate
    add   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4          ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4          ! Target carries a context in 60:48
    brz   %g4, 1f
    nop
    ! Debug: miss_debug = {way0 PA, target, way0 tag, way1 tag}.  Values are
    ! written through the bypass ASI; the C dispatcher prints them.
    sub   %g2, TSB_WAY_BYTES, %g2
    sethi %hi(miss_debug), %g4
    or    %g4, %lo(miss_debug), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    stxa  %g2, [%g4] 0x15
    add   %g4, 8, %g5
    stxa  %g3, [%g5] 0x15
    ldxa  [%g2] 0x15, %g3
    add   %g5, 8, %g5
    stxa  %g3, [%g5] 0x15
    add   %g2, TSB_WAY_BYTES, %g2
    ldxa  [%g2] 0x15, %g3
    add   %g5, 8, %g5
    stxa  %g3, [%g5] 0x15
    ba    c_trap
    nop
1:
    add   %g2, 8, %g2
    ldxa  [%g2] 0x15, %g5
    brlz,pn %g5, 2f            ! V is bit 63: only a valid TTE is installed
    nop
    RECORD_MISS_DEBUG
    ba    c_trap
    nop
2:
    or    %g5, 1, %g5          ! G: handler entries must match every context
    stxa  %g5, [%g0] 0x5c       ! D-TLB Data In
    membar #Sync
    retry

    .globl astia_sparc64_miss_handlers_end
astia_sparc64_miss_handlers_end:


/*
 * TL>1 window spill/fill.  The alternate globals belong to the TL=1 handler,
 * so they are saved first; only %sp and the target window's registers are
 * touched afterwards.  One nesting level, like nested_miss.
 */
nested_spill:
    SAVE_AG
    SPILL_PUSH
    saved
    RESTORE_AG
    retry

nested_fill:
    SAVE_AG
    SPILL_POP
    restored
    RESTORE_AG
    retry

/*
 * TL>1 TLB miss.  The alternate globals already hold the TL=1 handler's
 * state, so they are saved in nested_scratch through the bypass ASI (base in
 * %g7, reserved by the TL=1 handler) before the TSB lookup runs.  On success
 * the TTE is installed and the globals restored before retry.  Only one
 * nesting level is supported: TL=3 reuses the slot.
 */
nested_miss:
    /*
     * Before TSB activation the outer trap may be a firmware miss handler.
     * Its handler owns the MMU globals, so preserve nothing here: continue
     * the same trap through firmware's TL>1 vector.  Once Astia owns the TSB,
     * use the saved-global path below for nested misses in our handlers.
     */
    sethi %hi(tsb_ready), %g4
    or    %g4, %lo(tsb_ready), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    ldxa  [%g4] 0x15, %g4
    brz   %g4, delegate_nested_miss
    nop

    stxa  %g1, [%g7] 0x15
    add   %g7, 8, %g1
    stxa  %g2, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g3, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g4, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g5, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g6, [%g1] 0x15
    add   %g1, 8, %g1
    stxa  %g7, [%g1] 0x15

    rdpr  %tt, %g2
    sethi %hi(miss_debug), %g4
    or    %g4, %lo(miss_debug), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    add   %g4, 32, %g5
    stxa  %g2, [%g5] 0x15
    and   %g2, 8, %g2
    brz   %g2, .Lnest_instruction
    nop

    /* Data miss */
    ldxa  [%g0] 0x59, %g2
    ldxa  [%g0] 0x58, %g3
    sethi %hi(KERNEL_LOAD_DELTA), %g4
    or    %g4, %lo(KERNEL_LOAD_DELTA), %g4
    sub   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4        ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4        ! Target carries a context in 60:48
    brz   %g4, .Lnest_data_hit
    nop
    sethi %hi(TSB_WAY_BYTES), %g4
    or    %g4, %lo(TSB_WAY_BYTES), %g4
    add   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4        ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4        ! Target carries a context in 60:48
    brz   %g4, .Lnest_data_hit
    nop
    ba    .Lnest_park
    nop
.Lnest_data_hit:
    add   %g2, 8, %g2
    ldxa  [%g2] 0x15, %g5
    srlx  %g5, 63, %g4         ! TTE.V: never install an invalid entry
    brz   %g4, .Lnest_park
    nop
    or    %g5, 1, %g5          ! G: handler entries must match every context
    stxa  %g5, [%g0] 0x5c       ! D-TLB Data In
    membar #Sync
    ba    .Lnest_restore
    nop

.Lnest_instruction:
    ldxa  [%g0] 0x51, %g2
    ldxa  [%g0] 0x50, %g3
    sethi %hi(KERNEL_LOAD_DELTA), %g4
    or    %g4, %lo(KERNEL_LOAD_DELTA), %g4
    sub   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4        ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4        ! Target carries a context in 60:48
    brz   %g4, .Lnest_instruction_hit
    nop
    sethi %hi(TSB_WAY_BYTES), %g4
    or    %g4, %lo(TSB_WAY_BYTES), %g4
    add   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g4
    xor   %g3, %g4, %g4
    sllx  %g4, 22, %g4        ! compare the VA tag only: the Tag
    srlx  %g4, 22, %g4        ! Target carries a context in 60:48
    brz   %g4, .Lnest_instruction_hit
    nop
    ba    .Lnest_park
    nop
.Lnest_instruction_hit:
    add   %g2, 8, %g2
    ldxa  [%g2] 0x15, %g5
    srlx  %g5, 63, %g4         ! TTE.V: never install an invalid entry
    brz   %g4, .Lnest_park
    nop
    or    %g5, 1, %g5          ! G: handler entries must match every context
    stxa  %g5, [%g0] 0x54       ! I-TLB Data In
    membar #Sync

.Lnest_restore:
    /* scratch = {g1, g2, g3, g4, g5, g6, g7} at +0..+48 */
    sethi %hi(nested_scratch), %g1
    or    %g1, %lo(nested_scratch), %g1
    sethi %hi(KERNEL_LOAD_DELTA), %g2
    or    %g2, %lo(KERNEL_LOAD_DELTA), %g2
    sub   %g1, %g2, %g1
    add   %g1, 40, %g7
    ldxa  [%g7] 0x15, %g6
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g5
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g4
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g3
    sub   %g7, 8, %g7
    ldxa  [%g7] 0x15, %g2
    add   %g1, 48, %g7
    ldxa  [%g7] 0x15, %g7
    ldxa  [%g1] 0x15, %g1
    retry

delegate_nested_miss:
    sethi %hi(firmware_tba), %g4
    or    %g4, %lo(firmware_tba), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   %g4, %g5, %g4
    add   %g4, 0x4000, %g4
    ldxa  [%g4] 0x15, %g4
    rdpr  %tt, %g1
    sllx  %g1, 5, %g5
    add   %g4, %g5, %g5
    jmp   %g5
    nop

.Lnest_park:
    /* Report target:slot:tpc:tstate on the UART and halt.  The monitor read
       of miss_debug from this state was unreliable, and the park is the last
       thing this CPU does.  PUTHEX destroys its argument and %g3, and PUTC
       clobbers %g4/%g6/%g7 - so %g3 is copied to %g5 first, %g1 holds %tpc,
       and %tstate is read again just before its print (it does not change). */
    rdpr  %tpc, %g1
    mov   %g3, %g5
    PUTHEX %g5
    mov   0x3a, %g5
    PUTC  %g5
    PUTHEX %g2
    mov   0x3a, %g5
    PUTC  %g5
    PUTHEX %g1
    mov   0x3a, %g5
    PUTC  %g5
    rdpr  %tstate, %g5
    PUTHEX %g5
    mov   0xd, %g5
    PUTC  %g5
    mov   0xa, %g5
    PUTC  %g5
.Lnest_halt:
    /* Park without re-running the recording above: a second pass reloads
       %g2 from the slot and would dereference a tag value as an address. */
    ba    .Lnest_halt
    nop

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

    /* Record the trap for a debugger; the handler parks right after.
       Through the bypass ASI: a translated access here could itself miss. */
    sethi %hi(bad_trap_count), %g2
    or    %g2, %lo(bad_trap_count), %g2
    sethi %hi(KERNEL_LOAD_DELTA), %g4
    or    %g4, %lo(KERNEL_LOAD_DELTA), %g4
    sub   %g2, %g4, %g2
    ldxa  [%g2] 0x15, %g3
    add   %g3, 1, %g3
    stxa  %g3, [%g2] 0x15

park:
    ba    park
    nop

/*
 * Entry into the C trap dispatcher for TL=1 traps the port cannot handle.
 * Builds a trap frame on the dedicated trap stack and calls
 * astia_sparc64_trap_dispatch, which reports and halts.  %g1 carries TT.
 *
 * Nested traps do not come here: they have already clobbered the shared
 * alternate globals, so the TBA second half parks them instead.
 */
/*
 * Seed every register window with a valid, biased %o6.
 *
 * A window whose %o6 is zero faults (TT 0x34) the moment it is spilled.
 * Walk the whole ring once over a scratch stack so each window's %o6 points
 * at mapped memory, and optionally report the eight values in `out`.
 */
    .globl astia_sparc64_seed_windows
astia_sparc64_seed_windows:
    mov   %sp, %g2              ! caller's stack pointer
    mov   %o0, %g3              ! report array (globals survive window rotation)
    sethi %hi(seed_stack_top), %g1
    or    %g1, %lo(seed_stack_top), %g1
    /* The window save area is [%sp + 2047, %sp + 2175): leave 0x100 of
       headroom so it stays inside the seed stack and cannot overwrite the
       data placed after seed_stack_top. */
    sub   %g1, 0x8ff, %g1
    mov   %g1, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    save  %sp, -0x40, %sp
    ! Record each window's %o6 while walking back: out[cwp] = %o6.
    mov   8, %g4
1:
    rdpr  %cwp, %g5
    brz,pn %g3, 2f
    nop
    sllx  %g5, 3, %g5
    add   %g3, %g5, %g5
    stx   %o6, [%g5]
2:
    deccc %g4
    bz    3f
    nop
    restore %g0, %g0, %g0
    ba    1b
    nop
3:
    mov   %g2, %sp
    retl
    nop

c_trap:
    /*
     * The ABI stack pointer carries the 2047 bias (%%sp is 1 mod 8), so the
     * frame cannot be %%sp-relative.  It goes to fixed storage instead; the
     * trap stack is only the C stack.
     */
    SET_NESTED_SCRATCH
    sethi %hi(trap_frame_storage), %g2
    or    %g2, %lo(trap_frame_storage), %g2
    stx   %o0, [%g2 + TRAP_FRAME_O0]
    stx   %o1, [%g2 + TRAP_FRAME_O1]
    stx   %o2, [%g2 + TRAP_FRAME_O2]
    stx   %o3, [%g2 + TRAP_FRAME_O3]
    stx   %o4, [%g2 + TRAP_FRAME_O4]
    stx   %o5, [%g2 + TRAP_FRAME_O5]
    stx   %o6, [%g2 + TRAP_FRAME_SP]
    stx   %o7, [%g2 + TRAP_FRAME_O7]
    stx   %l0, [%g2 + TRAP_FRAME_L0]
    stx   %l1, [%g2 + TRAP_FRAME_L1]
    stx   %l2, [%g2 + TRAP_FRAME_L2]
    stx   %l3, [%g2 + TRAP_FRAME_L3]
    stx   %l4, [%g2 + TRAP_FRAME_L4]
    stx   %l5, [%g2 + TRAP_FRAME_L5]
    stx   %l6, [%g2 + TRAP_FRAME_L6]
    stx   %l7, [%g2 + TRAP_FRAME_L7]
    stx   %i0, [%g2 + TRAP_FRAME_I0]
    stx   %i1, [%g2 + TRAP_FRAME_I1]
    stx   %i2, [%g2 + TRAP_FRAME_I2]
    stx   %i3, [%g2 + TRAP_FRAME_I3]
    stx   %i4, [%g2 + TRAP_FRAME_I4]
    stx   %i5, [%g2 + TRAP_FRAME_I5]
    stx   %i6, [%g2 + TRAP_FRAME_I6]
    stx   %i7, [%g2 + TRAP_FRAME_I7]
    rdpr  %tpc, %g3
    stx   %g3, [%g2 + TRAP_FRAME_TPC]
    rdpr  %tnpc, %g3
    stx   %g3, [%g2 + TRAP_FRAME_TNPC]
    rdpr  %tstate, %g3
    stx   %g3, [%g2 + TRAP_FRAME_TSTATE]
    stx   %g1, [%g2 + TRAP_FRAME_TT]

    sethi %hi(active_kernel_stack_top), %g3
    or    %g3, %lo(active_kernel_stack_top), %g3
    ldx   [%g3], %g3
    /* 0x87f = the 0x7ff V9 bias plus the 128-byte entry-window save area.
       stack_top is 16-byte aligned (heap alignment 16), so %sp is 1 mod 16:
       exactly the ABI's biased stack pointer, the same value
       context_prepare_kernel and the ring-3 trampoline install. */
    sub   %g3, 0x87f, %g3
    mov   %g3, %sp
    mov   %g2, %o0
    call  astia_sparc64_trap_dispatch
    nop
    brnz  %o0, 2f            ! repaired: re-execute the faulting instruction
    nop
1:
    ba    1b
    nop
2:
    /* Unwind to the interrupted window before retrying: the C dispatcher
       may have returned in a different window than the trap entered in. */
    rdpr  %tstate, %g4
    and   %g4, 0x7, %g4
    UNWIND_TO %g4
    retry

#ifdef ASTIA_SPARC64_GENERIC
/*
 * Software-trap syscall entry (TT 0x16d, `ta 0x6d`).
 *
 * Entered at TL=1 in the caller's window.  %g1 carries the call number and
 * %o0-%o5 the arguments; the alternate globals are scratch here, the window
 * registers are not.  The window's caller-saved half is copied into this
 * thread's return image on its kernel stack, the C door runs there too, and
 * `done` restores the hardware-saved TSTATE (ring 3 state) at TNPC with the
 * result in %o0.
 */
syscall_entry:
    SET_NESTED_SCRATCH
    sethi %hi(active_kernel_stack_top), %g2
    or    %g2, %lo(active_kernel_stack_top), %g2
    ldx   [%g2], %g2
    sub   %g2, 0x100, %g2
    stx   %g0, [%g2 + SYSCALL_IMAGE_MODE]
    stx   %o0, [%g2 + SYSCALL_IMAGE_O + 0x00]
    stx   %o1, [%g2 + SYSCALL_IMAGE_O + 0x08]
    stx   %o2, [%g2 + SYSCALL_IMAGE_O + 0x10]
    stx   %o3, [%g2 + SYSCALL_IMAGE_O + 0x18]
    stx   %o4, [%g2 + SYSCALL_IMAGE_O + 0x20]
    stx   %o5, [%g2 + SYSCALL_IMAGE_O + 0x28]
    stx   %o6, [%g2 + SYSCALL_IMAGE_SP]
    stx   %o7, [%g2 + SYSCALL_IMAGE_O7]
    stx   %l0, [%g2 + SYSCALL_IMAGE_CALLEE + 0x00]
    stx   %l1, [%g2 + SYSCALL_IMAGE_CALLEE + 0x08]
    stx   %l2, [%g2 + SYSCALL_IMAGE_CALLEE + 0x10]
    stx   %l3, [%g2 + SYSCALL_IMAGE_CALLEE + 0x18]
    stx   %l4, [%g2 + SYSCALL_IMAGE_CALLEE + 0x20]
    stx   %l5, [%g2 + SYSCALL_IMAGE_CALLEE + 0x28]
    stx   %l6, [%g2 + SYSCALL_IMAGE_CALLEE + 0x30]
    stx   %l7, [%g2 + SYSCALL_IMAGE_CALLEE + 0x38]
    stx   %i6, [%g2 + SYSCALL_IMAGE_I6]
    stx   %i7, [%g2 + SYSCALL_IMAGE_I7]
    stx   %i0, [%g2 + SYSCALL_IMAGE_I0]
    stx   %i1, [%g2 + SYSCALL_IMAGE_I1]
    stx   %i2, [%g2 + SYSCALL_IMAGE_I2]
    stx   %i3, [%g2 + SYSCALL_IMAGE_I3]
    stx   %i4, [%g2 + SYSCALL_IMAGE_I4]
    stx   %i5, [%g2 + SYSCALL_IMAGE_I5]
    rdpr  %tpc, %g3
    stx   %g3, [%g2 + SYSCALL_IMAGE_TPC]
    rdpr  %tnpc, %g3
    stx   %g3, [%g2 + SYSCALL_IMAGE_TNPC]
    rdpr  %tstate, %g3
    stx   %g3, [%g2 + SYSCALL_IMAGE_TSTATE]

    /* The call number travels in the caller's %g1, which lives in the other
       global bank (AG0); at TL=1 %g1-%g7 are the alternate globals.  Flip
       PSTATE.AG around the read and park the number in %o7 (already saved).
       PSTATE itself is bank-independent, so each side re-reads it - and the
       second re-read must not use a %g register, which would be the user's
       bank by then: %o6 is already saved in the image and is free here. */
    rdpr  %pstate, %g4
    xor   %g4, 1, %g4
    wrpr  %g4, %g0, %pstate
    mov   %g1, %o7
    rdpr  %pstate, %o6
    xor   %o6, 1, %o6
    wrpr  %o6, %g0, %pstate

    sethi %hi(active_kernel_stack_top), %g3
    or    %g3, %lo(active_kernel_stack_top), %g3
    ldx   [%g3], %g3
    sub   %g3, 0x87f, %g3
    mov   %g3, %sp
    mov   %o7, %o0
    mov   %g2, %o1
    call  astia_sparc64_syscall_dispatch
    nop

    /* Reload the window's caller-saved half; the C door wrote the result
       into the image's %o0 slot.  TPC/TNPC/TSTATE still hold the values the
       hardware saved at the ta, so `done` returns exactly to the caller. */
    sethi %hi(active_kernel_stack_top), %g2
    or    %g2, %lo(active_kernel_stack_top), %g2
    ldx   [%g2], %g2
    sub   %g2, 0x100, %g2
    /* The async C door returns without unwinding its SAVEs, so the ring may
       sit in a later window than the trap entered in - and the %o restore
       below is only correct in the entry window.  Unwind to the window the
       resume image will select. */
    ldx   [%g2 + SYSCALL_IMAGE_TSTATE], %g4
    and   %g4, 0x7, %g4
    UNWIND_TO %g4
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x00], %o0
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x08], %o1
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x10], %o2
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x18], %o3
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x20], %o4
    ldx   [%g2 + SYSCALL_IMAGE_O + 0x28], %o5
    ldx   [%g2 + SYSCALL_IMAGE_SP], %o6
    ldx   [%g2 + SYSCALL_IMAGE_O7], %o7
    /* Apply the resume image: for an ordinary syscall these are the values
       the hardware saved at the ta, for execve/signal delivery the C door
       replaced them.  TSTATE goes last because `done` consumes it. */
    ldx   [%g2 + SYSCALL_IMAGE_TPC], %g3
    wrpr  %g3, %g0, %tpc
    ldx   [%g2 + SYSCALL_IMAGE_TNPC], %g3
    wrpr  %g3, %g0, %tnpc
    ldx   [%g2 + SYSCALL_IMAGE_TSTATE], %g3
    wrpr  %g3, %g0, %tstate
    done
#endif

#ifdef ASTIA_SPARC64_GENERIC
/*
 * First entry of a forked user context.  context_prepare_fork selects the
 * parent image's CWP in context_switch and enters here with %o6 pointing at
 * the copied ta image on the child's kernel stack.  The selected window was
 * loaded from the child context (the parent's %l and %i); this restores the
 * parent's %o registers - with %o0 = 0, the child's fork return - and
 * returns to the instruction after the ta.
 */
    .globl astia_sparc64_fork_entry
    .type astia_sparc64_fork_entry, @function
astia_sparc64_fork_entry:
    mov   %o6, %g1
    ldx   [%g1 + SYSCALL_IMAGE_TPC], %g2
    ldx   [%g1 + SYSCALL_IMAGE_TNPC], %g3
    ldx   [%g1 + SYSCALL_IMAGE_O + 0x08], %o1
    ldx   [%g1 + SYSCALL_IMAGE_O + 0x10], %o2
    ldx   [%g1 + SYSCALL_IMAGE_O + 0x18], %o3
    ldx   [%g1 + SYSCALL_IMAGE_O + 0x20], %o4
    ldx   [%g1 + SYSCALL_IMAGE_O + 0x28], %o5
    ldx   [%g1 + SYSCALL_IMAGE_SP], %o6
    ldx   [%g1 + SYSCALL_IMAGE_O7], %o7
    mov   %g0, %o0
    /* Enter ring 3 from this window: TSTATE is composed from the live
       PSTATE plus the CWP context_switch selected (the image's). */
    wrpr  %g0, 1, %tl
    wrpr  %g2, %tpc
    wrpr  %g3, %tnpc
    rdpr  %pstate, %g5
    andn  %g5, 0x7, %g5
    or    %g5, 0x2, %g5
    rdpr  %cwp, %g4
    sllx  %g5, 8, %g5
    or    %g5, %g4, %g5
    wrpr  %g5, %tstate
    done
    nop
    .size astia_sparc64_fork_entry, . - astia_sparc64_fork_entry
#endif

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
    SET_NESTED_SCRATCH
    /* Mask further interrupts for the duration of the handler: a %tick
       taken at TL=2 has no entry and parks the kernel (astiakrn#1229).
       PIL is saved in %g7 (unused below) and restored explicitly: retry's
       PSTATE restore only covers PIL's low two bits. */
    rdpr  %pil, %g7
    wrpr  %g0, 15, %pil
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

    wrpr  %g7, %g0, %pil

    /* Record whether this tick interrupted user mode: the deferred drain in
       the scheduler runs later, in process context, and cannot read this
       trap's TSTATE.  PSTATE.PRIV is TSTATE bit 10. */
    rdpr  %tstate, %g4
    srlx  %g4, 10, %g4
    and   %g4, 1, %g4
    xor   %g4, 1, %g4
    sethi %hi(tick_from_user), %g5
    or    %g5, %lo(tick_from_user), %g5
    stx   %g4, [%g5]

    retry

#ifdef ASTIA_SPARC64_GENERIC
/*
 * TT_IVEC (0x60): a Sabre line was delivered.  The vector (INO) is in
 * ivec_data[0]; the C half dispatches the line, writes the ICLR and clears the
 * receive status.  The trap leaves interrupts globally disabled (PSTATE.IG),
 * so no other trap can preempt the acknowledgement.
 */
ivec_irq:
    SET_NESTED_SCRATCH
    sethi %hi(active_kernel_stack_top), %g3
    or    %g3, %lo(active_kernel_stack_top), %g3
    ldx   [%g3], %g3
    sub   %g3, 0x87f, %g3
    mov   %g3, %sp
    call  astia_sparc64_ivec_dispatch
    nop
    retry
#endif

    .globl astia_sparc64_trap_code_end
astia_sparc64_trap_code_end:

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
    /* Set by the %tick trap: 1 when it interrupted user mode (astiakrn#1194).
       One word is enough for this uniprocessor port. */
    .globl tick_from_user
tick_from_user:
    .xword 0
    .globl bad_trap_count
bad_trap_count:
    .xword 0
    .globl window_spill_count
window_spill_count:
    .xword 0
    .globl window_fill_count
window_fill_count:
    .xword 0
    .globl tsb_ready
tsb_ready:
    .xword 0
    /* Alternate-global save area for one nested trap level. */
    .balign 32
    .globl nested_scratch
nested_scratch:
    .xword 0, 0, 0, 0, 0, 0, 0, 0

    /* Scratch stack for the ring seed walk: eight windows with room for
       their save areas. */
    .balign 64
seed_stack:
    .space 0x1000
seed_stack_top:

    /* {kind, cwp, %sp, %i7} of the last 32 window spills/fills. */
    .balign 8
window_log_count:
    .space 8
window_log:
    .space 0x900

    /* Active spill LIFO: the running context's spill state, or the boot
       scratch before the first context switch.  Maintained by context.S. */
    .balign 8
    .globl active_spill_state
active_spill_state:
    .xword boot_spill_state

    /* Trap stack top of the running thread: its own kernel stack, written by
       cpu::set_kernel_stack on every switch.  The boot trap stack below is
       only the fallback until the first context switch (astiakrn#1114). */
    .balign 8
    .globl active_kernel_stack_top
active_kernel_stack_top:
    .xword trap_stack_top

    /* Boot scratch: 8 depth counters followed by 8 x 16 window images. */
    .globl boot_spill_state
boot_spill_state:
    .space 0x4040

    /* Set when a spill LIFO overflowed or underflowed. */
    .globl spill_ring_fault
spill_ring_fault:
    .xword 0

    /* Debug counters for the spill LIFO: the deepest per-window depth ever
       seen and the number of overflow/underflow containments.  Reported by
       the C trap dispatcher; they never gate the handler. */
    .balign 8
    .globl spill_depth_max
spill_depth_max:
    .xword 0
    .globl spill_violation_count
spill_violation_count:
    .xword 0

    .globl miss_debug
miss_debug:
    /* Four records of {%tpc, Tag Target, %tl, TT}, one per trap level. */
    .xword 0, 0, 0, 0, 0, 0, 0, 0
    .xword 0, 0, 0, 0, 0, 0, 0, 0

    /*
     * Stack for the C trap dispatcher.  It is used instead of the interrupted
     * stack so the frame survives even when the trap came from a bad stack.
     * The entry window needs the usual 2047 bias plus 128 bytes of save area
     * below trap_stack_top; the frame itself grows upward from %sp.
     *
     * 64 KiB: the dispatcher's C call chain (page-map resolution into the heap
     * allocator) used more than the old 8 KiB and walked off the bottom.
     */
    .balign 8
    .globl trap_frame_storage
trap_frame_storage:
    .space TRAP_FRAME_SIZE

    /* One 8 KiB page between the frame storage and the trap stack stays
       unmapped after the paging step: a stack overflow faults instead of
       silently corrupting adjacent .data. */
    .balign 0x2000
    .globl trap_stack_guard
trap_stack_guard:
    .space 0x2000

    .balign 16
    .globl trap_stack_bottom
trap_stack_bottom:
    .space 0x10000
    .globl trap_stack_top
trap_stack_top:

    .section .note.GNU-stack, "", @progbits
