/*
 * SPARC V8 cooperative context switch.
 *
 * The C++ side owns the layout (src/arch/sparc/context.hpp):
 *
 *   0x00 %o6 (SP)   0x04 %o7 (return)   0x08 PSR
 *   0x0c %l0 ... 0x28 %l7
 *   0x2c %i0 ... 0x48 %i7
 *   0x4c %g7 (thread pointer)
 *   0x50 WIM        0x54 ring captured flag
 *   0x58 ring[8][16]: window w, %l0-%l7 at +0, %i0-%i7 at +0x20
 *
 * context_switch is a leaf routine: no SAVE runs, so %l/%i still belong to
 * the caller's window and %o6/%o7 are the caller's stack and return address.
 *
 * The register ring is a CPU-wide resource, so a switch must carry all of it:
 * saving only the caller's window leaves every other window of the resumed
 * thread holding the previous thread's (or a trap handler's) registers, and
 * WIM describes the previous thread's spill boundary.  The save/restore loops
 * rotate CWP with WRPSR (which does not consult WIM) and keep all loop state
 * in %g registers, because the %l/%i names follow the rotation.  Traps are
 * masked at PIL 15 while the scheduler switches, and the loops only touch
 * mapped context memory, so no window trap can interleave.
 */
.equ CTX_SP,         0x00
.equ CTX_O7,         0x04
.equ CTX_PSR,        0x08
.equ CTX_L,          0x0c
.equ CTX_I,          0x2c
.equ CTX_TP,         0x4c
.equ CTX_WIM,        0x50
.equ CTX_RING_SAVED, 0x54
.equ CTX_RING,       0x58
/* FPU image (context.hpp fpu_state): %f0-%f31, %fsr, %fprs, valid.
 *
 * It sits at a small offset on purpose: the V8 load/store displacement is a
 * signed 13-bit immediate and offsets past 0xfff are silently truncated by
 * the integrated assembler.  The C++ header pins the reachable range. */
.equ CTX_FPU,        600
.equ FPU_FSR,        128
.equ FPU_FPRS,       132
.equ FPU_VALID,      136
/* One window spill_slot is 8192 bytes; eight of them per context. */
.equ SPILL_STATE_WORDS, 16384
.equ CTX_SPILL,      (600 + 140)
/*
 * The per-thread trap stack, depth and trap-stack ownership follow.  The top
 * is diagnostic only: the live top is derived from the base and depth.
 */
.equ CTX_TRAP_STACK_TOP, (CTX_SPILL + 8 * 8192)
.equ CTX_TRAP_DEPTH,     (CTX_SPILL + 8 * 8192 + 4)
.equ CTX_TRAP_STACK_BASE, (CTX_SPILL + 8 * 8192 + 12)
.equ CTX_TRAP_ABANDON,   (CTX_SPILL + 8 * 8192 + 16)

/* Same geometry as context.hpp and trap.S. */
.equ TRAP_SLICE_SHIFT,  15
.equ TRAP_MAX_NEST,     3
.equ TRAP_FRAME_BYTES,  160
.equ TRAP_SNAPSHOT_BYTES, 552
.equ TRAP_CALLEE_BYTES,  96
.equ TRAP_LEVEL_BYTES,  (TRAP_FRAME_BYTES + TRAP_SNAPSHOT_BYTES + TRAP_CALLEE_BYTES)

        .section .text, "ax"
        .align 4

/*
 * Save/load the floating-point register file.  Both run with PSR.EF set by
 * the caller (an FP instruction traps when it is clear) and only use the
 * caller's volatile %o registers as scratch.
 */
.macro fpu_save base, tmp
        std     %f0, [\base + CTX_FPU + 0x00]
        std     %f2, [\base + CTX_FPU + 0x08]
        std     %f4, [\base + CTX_FPU + 0x10]
        std     %f6, [\base + CTX_FPU + 0x18]
        std     %f8, [\base + CTX_FPU + 0x20]
        std     %f10, [\base + CTX_FPU + 0x28]
        std     %f12, [\base + CTX_FPU + 0x30]
        std     %f14, [\base + CTX_FPU + 0x38]
        std     %f16, [\base + CTX_FPU + 0x40]
        std     %f18, [\base + CTX_FPU + 0x48]
        std     %f20, [\base + CTX_FPU + 0x50]
        std     %f22, [\base + CTX_FPU + 0x58]
        std     %f24, [\base + CTX_FPU + 0x60]
        std     %f26, [\base + CTX_FPU + 0x68]
        std     %f28, [\base + CTX_FPU + 0x70]
        std     %f30, [\base + CTX_FPU + 0x78]
        st      %fsr, [\base + CTX_FPU + FPU_FSR]
        rd      %fprs, \tmp
        st      \tmp, [\base + CTX_FPU + FPU_FPRS]
        mov     1, \tmp
        st      \tmp, [\base + CTX_FPU + FPU_VALID]
.endm

.macro fpu_load base, tmp
        ld      [\base + CTX_FPU + FPU_VALID], \tmp
        cmp     \tmp, 0
        be      9f
        nop
        ldd     [\base + CTX_FPU + 0x00], %f0
        ldd     [\base + CTX_FPU + 0x08], %f2
        ldd     [\base + CTX_FPU + 0x10], %f4
        ldd     [\base + CTX_FPU + 0x18], %f6
        ldd     [\base + CTX_FPU + 0x20], %f8
        ldd     [\base + CTX_FPU + 0x28], %f10
        ldd     [\base + CTX_FPU + 0x30], %f12
        ldd     [\base + CTX_FPU + 0x38], %f14
        ldd     [\base + CTX_FPU + 0x40], %f16
        ldd     [\base + CTX_FPU + 0x48], %f18
        ldd     [\base + CTX_FPU + 0x50], %f20
        ldd     [\base + CTX_FPU + 0x58], %f22
        ldd     [\base + CTX_FPU + 0x60], %f24
        ldd     [\base + CTX_FPU + 0x68], %f26
        ldd     [\base + CTX_FPU + 0x70], %f28
        ldd     [\base + CTX_FPU + 0x78], %f30
        ld      [\base + CTX_FPU + FPU_FSR], %fsr
        ld      [\base + CTX_FPU + FPU_FPRS], \tmp
        wr      \tmp, %fprs
        ba      8f
        nop
9:
        /* Never executed FP: hand back a zeroed file, not the last one. */
        st      %g0, [\base + CTX_FPU + FPU_FSR]
        st      %g0, [\base + CTX_FPU + FPU_FPRS]
        ld      [\base + CTX_FPU + FPU_FSR], %fsr
        wr      %g0, %fprs
        mov     %g0, %o4
        mov     %g0, %o5
        std     %o4, [\base + CTX_FPU + 0x00]
        std     %o4, [\base + CTX_FPU + 0x08]
        std     %o4, [\base + CTX_FPU + 0x10]
        std     %o4, [\base + CTX_FPU + 0x18]
        std     %o4, [\base + CTX_FPU + 0x20]
        std     %o4, [\base + CTX_FPU + 0x28]
        std     %o4, [\base + CTX_FPU + 0x30]
        std     %o4, [\base + CTX_FPU + 0x38]
        std     %o4, [\base + CTX_FPU + 0x40]
        std     %o4, [\base + CTX_FPU + 0x48]
        std     %o4, [\base + CTX_FPU + 0x50]
        std     %o4, [\base + CTX_FPU + 0x58]
        std     %o4, [\base + CTX_FPU + 0x60]
        std     %o4, [\base + CTX_FPU + 0x68]
        std     %o4, [\base + CTX_FPU + 0x70]
        std     %o4, [\base + CTX_FPU + 0x78]
8:
.endm

        .global context_switch
        .type context_switch, #function
context_switch:
        /* Save the caller's window into *old (%o0). */
        mov     %o0, %g1
        mov     %o1, %g2

        /*
         * Carry the floating-point file with the ring.  The FPU is a
         * CPU-wide resource like the register windows: save the outgoing
         * image and install the incoming one (or a zeroed file) while the
         * switch still runs on the outgoing context.  EF must be set to
         * touch %f registers, and interrupts stay masked for the duration;
         * the original PSR is restored afterwards.
         */
        rd      %psr, %o2
        or      %o2, 0x1f00, %o3
        wr      %o3, %psr
        nop
        nop
        nop
        fpu_save %o0, %o3
        fpu_load %o1, %o3
        wr      %o2, %psr
        nop
        nop
        nop

        /*
         * Trap state is per thread: the trap stack and nesting depth of the
         * trap this switch runs inside belong to the outgoing context, and
         * the incoming context resumes with its own.
         */
        sethi   %hi(CTX_TRAP_DEPTH), %g5
        or      %g5, %lo(CTX_TRAP_DEPTH), %g5
        add     %g1, %g5, %g6
        /*
         * An abandoned context never resumes its trap, so record depth 0 for
         * it - but leave the live trap_nest_depth alone: it still describes
         * this trap until the incoming context is loaded below.
         */
        ld      [%g6 + (CTX_TRAP_ABANDON - CTX_TRAP_DEPTH)], %g3
        cmp     %g3, 0
        bne     1f
        nop
        sethi   %hi(trap_nest_depth), %g3
        ld      [%g3 + %lo(trap_nest_depth)], %g4
        st      %g4, [%g6]
        ba      2f
        nop
1:
        st      %g0, [%g6]
2:
        sethi   %hi(astia_sparc_trap_stack_top), %g3
        ld      [%g3 + %lo(astia_sparc_trap_stack_top)], %g4
        /* Diagnostic only: nothing restores the live path from this field. */
        st      %g4, [%g6 + (CTX_TRAP_STACK_TOP - CTX_TRAP_DEPTH)]

        /*
         * Rebuild the incoming thread's top from its authoritative base.
         * The live frames of a suspended chain stay anchored at the full
         * top: level k is at top - k * slice - TRAP_LEVEL_BYTES, so a resume
         * at depth d must find level d-1 exactly where the trap entry left
         * it.  Shifting the top down by the depth would move every resumed
         * frame by one slice per level and return into an unwritten frame.
         * The depth itself is still restored for the nesting bookkeeping.
         */
        add     %g2, %g5, %g6
        ld      [%g6], %g4
        sethi   %hi(trap_nest_depth), %g3
        st      %g4, [%g3 + %lo(trap_nest_depth)]
        ld      [%g6 + (CTX_TRAP_STACK_BASE - CTX_TRAP_DEPTH)], %g5
        set     (TRAP_MAX_NEST << TRAP_SLICE_SHIFT), %g3
        add     %g5, %g3, %g5
        sethi   %hi(astia_sparc_trap_stack_top), %g3
        st      %g5, [%g3 + %lo(astia_sparc_trap_stack_top)]

        st      %o6, [%g1 + CTX_SP]
        st      %o7, [%g1 + CTX_O7]
        rd      %psr, %g3
        st      %g3, [%g1 + CTX_PSR]
        rd      %wim, %g4
        st      %g4, [%g1 + CTX_WIM]
        st      %l0, [%g1 + CTX_L + 0x00]
        st      %l1, [%g1 + CTX_L + 0x04]
        st      %l2, [%g1 + CTX_L + 0x08]
        st      %l3, [%g1 + CTX_L + 0x0c]
        st      %l4, [%g1 + CTX_L + 0x10]
        st      %l5, [%g1 + CTX_L + 0x14]
        st      %l6, [%g1 + CTX_L + 0x18]
        st      %l7, [%g1 + CTX_L + 0x1c]
        st      %i0, [%g1 + CTX_I + 0x00]
        st      %i1, [%g1 + CTX_I + 0x04]
        st      %i2, [%g1 + CTX_I + 0x08]
        st      %i3, [%g1 + CTX_I + 0x0c]
        st      %i4, [%g1 + CTX_I + 0x10]
        st      %i5, [%g1 + CTX_I + 0x14]
        st      %i6, [%g1 + CTX_I + 0x18]
        st      %i7, [%g1 + CTX_I + 0x1c]
        st      %g7, [%g1 + CTX_TP]

        /* Capture every window: w = 0..7, CWP <- w, store %l/%i. */
        mov     0, %g5
1:
        and     %g3, -32, %g4
        or      %g4, %g5, %g4
        wr      %g4, %psr
        nop
        nop
        nop
        sll     %g5, 6, %g6
        add     %g1, %g6, %g6
        add     %g6, CTX_RING, %g6
        st      %l0, [%g6 + 0x00]
        st      %l1, [%g6 + 0x04]
        st      %l2, [%g6 + 0x08]
        st      %l3, [%g6 + 0x0c]
        st      %l4, [%g6 + 0x10]
        st      %l5, [%g6 + 0x14]
        st      %l6, [%g6 + 0x18]
        st      %l7, [%g6 + 0x1c]
        st      %i0, [%g6 + 0x20]
        st      %i1, [%g6 + 0x24]
        st      %i2, [%g6 + 0x28]
        st      %i3, [%g6 + 0x2c]
        st      %i4, [%g6 + 0x30]
        st      %i5, [%g6 + 0x34]
        st      %i6, [%g6 + 0x38]
        st      %i7, [%g6 + 0x3c]
        inc     %g5
        cmp     %g5, 8
        bne     1b
        nop

        mov     1, %g4
        st      %g4, [%g1 + CTX_RING_SAVED]

        /*
         * The active spill LIFO belongs to the live ring.  Migrate it into
         * the outgoing context when it is not already there: the boot
         * scratch before the first switch, or the scratch a freshly
         * prepared context ran on.
         */
        sethi   %hi(active_spill_state), %g4
        ld      [%g4 + %lo(active_spill_state)], %g5
        add     %g1, CTX_SPILL, %g6
        cmp     %g5, %g6
        be      8f
        nop
        mov     %g5, %g7
        mov     %g6, %g5
        set     SPILL_STATE_WORDS, %g3
1:
        ld      [%g7], %g6
        st      %g6, [%g5]
        add     %g7, 4, %g7
        add     %g5, 4, %g5
        subcc   %g3, 1, %g3
        bnz     1b
        nop
8:
        /*
         * The incoming context's spill state becomes active when it restores
         * a captured ring.  A freshly prepared context keeps the live ring
         * (the single-window path below writes no WIM), so it keeps the live
         * spill state, moved to the boot scratch if needed.
         */
        ld      [%g2 + CTX_RING_SAVED], %g5
        cmp     %g5, 0
        be      9f
        nop
        add     %g2, CTX_SPILL, %g5
        sethi   %hi(active_spill_state), %g4
        st      %g5, [%g4 + %lo(active_spill_state)]
        ba      10f
        nop
9:
        sethi   %hi(boot_spill_state), %g6
        or      %g6, %lo(boot_spill_state), %g6
        sethi   %hi(active_spill_state), %g4
        ld      [%g4 + %lo(active_spill_state)], %g5
        cmp     %g5, %g6
        be      10f
        nop
        mov     %g5, %g7
        mov     %g6, %g5
        set     SPILL_STATE_WORDS, %g3
2:
        ld      [%g7], %g4
        st      %g4, [%g5]
        add     %g7, 4, %g7
        add     %g5, 4, %g5
        subcc   %g3, 1, %g3
        bnz     2b
        nop
        sethi   %hi(active_spill_state), %g4
        sethi   %hi(boot_spill_state), %g5
        or      %g5, %lo(boot_spill_state), %g5
        st      %g5, [%g4 + %lo(active_spill_state)]
10:

        /*
         * Restore `next` (%g2).  A context that has never been switched out
         * (fresh thread, first user entry) has no captured ring and keeps the
         * single-window path.
         */
        ld      [%g2 + CTX_RING_SAVED], %g4
        cmp     %g4, 0
        be      5f
        nop

        /* Restore every window of the target ring, then its exact PSR/WIM. */
        ld      [%g2 + CTX_PSR], %g3
        ld      [%g2 + CTX_WIM], %g4
        wr      %g4, %wim
        nop
        nop
        nop
        mov     0, %g5
2:
        and     %g3, -32, %g4
        or      %g4, %g5, %g4
        wr      %g4, %psr
        nop
        nop
        nop
        sll     %g5, 6, %g6
        add     %g2, %g6, %g6
        add     %g6, CTX_RING, %g6
        ld      [%g6 + 0x00], %l0
        ld      [%g6 + 0x04], %l1
        ld      [%g6 + 0x08], %l2
        ld      [%g6 + 0x0c], %l3
        ld      [%g6 + 0x10], %l4
        ld      [%g6 + 0x14], %l5
        ld      [%g6 + 0x18], %l6
        ld      [%g6 + 0x1c], %l7
        ld      [%g6 + 0x20], %i0
        ld      [%g6 + 0x24], %i1
        ld      [%g6 + 0x28], %i2
        ld      [%g6 + 0x2c], %i3
        ld      [%g6 + 0x30], %i4
        ld      [%g6 + 0x34], %i5
        ld      [%g6 + 0x38], %i6
        ld      [%g6 + 0x3c], %i7
        inc     %g5
        cmp     %g5, 8
        bne     2b
        nop
        /*
         * A context suspended inside a trap resumes its dispatch, which runs
         * with external interrupts masked at PIL 15.  The captured PSR can
         * still hold a lower level (a lock release inside the trap restored
         * one that was recorded before the mask), so re-apply the trap mask
         * here: otherwise a pending device interrupt re-enters the dispatcher
         * on top of the suspended levels.  RETT restores the interrupted PSR.
         */
        ld      [%g2 + CTX_TRAP_DEPTH], %g4
        cmp     %g4, 0
        be      3f
        nop
        or      %g3, 0xf00, %g3
3:
        wr      %g3, %psr
        nop
        nop
        nop
        ld      [%g2 + CTX_TP], %g7
        ld      [%g2 + CTX_SP], %o6
        ld      [%g2 + CTX_O7], %o7
        jmp     %o7 + 8
        nop

        /* Single-window restore for a freshly prepared context. */
5:
        ld      [%g2 + CTX_PSR], %g3
        ld      [%g2 + CTX_SP], %g5
        ld      [%g2 + CTX_O7], %g6
        /*
         * The CWP in the prepared PSR was chosen from the WIM at prepare
         * time, and the ring may have rotated since.  Derive it from the live
         * WIM instead: the trampoline runs in window C and RETT enters C+1,
         * which must be valid; C = invalid + 1 keeps the RETT target one
         * window above the ring boundary.  WIM itself is deliberately not
         * written: the ring's spill areas still describe the outgoing
         * context, and marking a new window invalid would make the first
         * overflow spill into an uninitialized window frame.
         */
        rd      %wim, %g4
        cmp     %g4, 0
        be      3f
        nop
        mov     0, %g7
1:
        andcc   %g4, 1, %g0
        bnz     2f
        nop
        srl     %g4, 1, %g4
        add     %g7, 1, %g7
        ba      1b
        nop
2:
        add     %g7, 1, %g7
        and     %g7, 7, %g7
        and     %g3, 0xffffffe0, %g3
        or      %g3, %g7, %g3
3:
        /*
         * Install a PSR with ET clear while the stack pointer still belongs
         * to the outgoing context, load the prepared window, install %o6,
         * then write the final PSR.
         */
        andn    %g3, 0x20, %g1
        wr      %g1, %psr
        nop
        nop
        nop
        ld      [%g2 + CTX_I + 0x00], %i0
        ld      [%g2 + CTX_I + 0x04], %i1
        ld      [%g2 + CTX_I + 0x08], %i2
        ld      [%g2 + CTX_I + 0x0c], %i3
        ld      [%g2 + CTX_I + 0x10], %i4
        ld      [%g2 + CTX_I + 0x14], %i5
        ld      [%g2 + CTX_I + 0x18], %i6
        ld      [%g2 + CTX_I + 0x1c], %i7
        ld      [%g2 + CTX_L + 0x00], %l0
        ld      [%g2 + CTX_L + 0x04], %l1
        ld      [%g2 + CTX_L + 0x08], %l2
        ld      [%g2 + CTX_L + 0x0c], %l3
        ld      [%g2 + CTX_L + 0x10], %l4
        ld      [%g2 + CTX_L + 0x14], %l5
        ld      [%g2 + CTX_L + 0x18], %l6
        ld      [%g2 + CTX_L + 0x1c], %l7
        ld      [%g2 + CTX_TP], %g7
        mov     %g5, %o6
        /*
         * With the incoming stack pointer installed, traps can be enabled:
         * the C trampoline's first SAVE may then overflow a window and be
         * serviced normally instead of halting in error mode.
         *
         * Only the C kernel trampoline needs that.  Every assembly
         * trampoline (user entry, fork entry) clears ET itself right before
         * its RETT; if traps stayed enabled there, a timer interrupt taken
         * at that WRPSR would resume with ET set by the interrupt's RETT,
         * and the trampoline's own RETT would then raise an
         * illegal-instruction trap.  Select by target address, not PSR.PS:
         * PS records the previous mode, and a kernel context created from a
         * user syscall has S=1, PS=0.
         *
         * Both paths rewrite PSR: the compare sets ICC, and an assembly
         * return must restore the context's condition codes too (with ET
         * clear), not just the kernel path's.
         */
        set     (astia_sparc_context_entry - 8), %g5
        cmp     %g6, %g5
        bne     7f
        nop
        or      %g3, 0x20, %g1
        wr      %g1, %psr
        nop
        nop
        nop
        ba      8f
        nop
7:
        wr      %g3, %psr
        nop
        nop
        nop
8:
        jmp     %g6 + 8
        nop
        .size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in %i0 and its argument in %i1 and points %o7 here.  The
 * trampoline is entered by context_switch's `jmp %o7 + 8`, so the return
 * address convention matches a normal call.
 */
        .align 4
        .global astia_sparc_context_entry
        .type astia_sparc_context_entry, #function
astia_sparc_context_entry:
        mov     %i0, %o0
        mov     %i1, %o1
        call    astia_sparc_context_start
        nop
        call    astia_sparc_context_returned
        nop
1:
        ba      1b
        nop
        .size astia_sparc_context_entry, . - astia_sparc_context_entry

/*
 * First user entry.  context_prepare_user_start set PSR.CWP to one below the
 * user window and cleared PSR.PS, so RETT advances into the user window and
 * restores PSR.S from PS (0 = user mode).  %l0 holds the user entry, while
 * this window's %i registers are the user window's %o registers.
 */
        .align 4
        .global astia_sparc_user_entry
        .type astia_sparc_user_entry, #function
astia_sparc_user_entry:
        mov     %l0, %l1
        add     %l1, 4, %l2
        rd      %psr, %g1
        andn    %g1, 0xf00, %g1
        /* RETT is a trap return: PSR.ET must be clear when it executes. */
        andn    %g1, 0x20, %g1
        wr      %g1, %psr
        nop
        nop
        jmp     %l1
        rett    %l2
        .size astia_sparc_user_entry, . - astia_sparc_user_entry

/*
 * Capture the live floating-point file into a context (fork inheritance).
 * The caller runs in a trap, so EF may already be set; the original PSR is
 * restored either way.  %o0 = context*.
 */
        .align 4
        .global astia_sparc_fpu_capture
        .type astia_sparc_fpu_capture, #function
astia_sparc_fpu_capture:
        rd      %psr, %o2
        or      %o2, 0x1f00, %o3
        wr      %o3, %psr
        nop
        nop
        nop
        fpu_save %o0, %o3
        wr      %o2, %psr
        nop
        nop
        nop
        retl
        nop
        .size astia_sparc_fpu_capture, . - astia_sparc_fpu_capture

/*
 * Capture the live floating-point file into a signal-context FP extension
 * (astia_sparc_signal_fp: %f0-%f31 as 16 doubleword pairs, %fsr, %fprs,
 * version).  The caller runs in a trap, so EF may already be set; the
 * original PSR is restored either way.  %o0 = astia_sparc_signal_fp*.
 */
        .align 4
        .global astia_sparc_capture_signal_fp
        .type astia_sparc_capture_signal_fp, #function
astia_sparc_capture_signal_fp:
        rd      %psr, %o2
        or      %o2, 0x1f00, %o3
        wr      %o3, %psr
        nop
        nop
        nop
        std     %f0, [%o0 + 0x00]
        std     %f2, [%o0 + 0x08]
        std     %f4, [%o0 + 0x10]
        std     %f6, [%o0 + 0x18]
        std     %f8, [%o0 + 0x20]
        std     %f10, [%o0 + 0x28]
        std     %f12, [%o0 + 0x30]
        std     %f14, [%o0 + 0x38]
        std     %f16, [%o0 + 0x40]
        std     %f18, [%o0 + 0x48]
        std     %f20, [%o0 + 0x50]
        std     %f22, [%o0 + 0x58]
        std     %f24, [%o0 + 0x60]
        std     %f26, [%o0 + 0x68]
        std     %f28, [%o0 + 0x70]
        std     %f30, [%o0 + 0x78]
        st      %fsr, [%o0 + 0x80]
        rd      %fprs, %o1
        st      %o1, [%o0 + 0x84]
        mov     1, %o1
        st      %o1, [%o0 + 0x88]
        wr      %o2, %psr
        nop
        nop
        nop
        retl
        nop
        .size astia_sparc_capture_signal_fp, . - astia_sparc_capture_signal_fp

/*
 * Install a saved signal-context FP extension back into the live file.
 * An unknown version means the context predates the extension (or was
 * rewritten by the handler): the file is left alone.  The caller runs in a
 * trap, so EF may already be set; the original PSR is restored either way.
 * %o0 = const void* signal context storage; the FP extension starts at
 * offset 256 (astia_sparc_signal_context_v2_t.fp).
 */
        .align 4
        .global astia_sparc_restore_signal_fp
        .type astia_sparc_restore_signal_fp, #function
astia_sparc_restore_signal_fp:
        add     %o0, 0x100, %o0
        ld      [%o0 + 0x88], %o1
        cmp     %o1, 1
        bne     9f
        nop
        rd      %psr, %o2
        or      %o2, 0x1f00, %o3
        wr      %o3, %psr
        nop
        nop
        nop
        ldd     [%o0 + 0x00], %f0
        ldd     [%o0 + 0x08], %f2
        ldd     [%o0 + 0x10], %f4
        ldd     [%o0 + 0x18], %f6
        ldd     [%o0 + 0x20], %f8
        ldd     [%o0 + 0x28], %f10
        ldd     [%o0 + 0x30], %f12
        ldd     [%o0 + 0x38], %f14
        ldd     [%o0 + 0x40], %f16
        ldd     [%o0 + 0x48], %f18
        ldd     [%o0 + 0x50], %f20
        ldd     [%o0 + 0x58], %f22
        ldd     [%o0 + 0x60], %f24
        ldd     [%o0 + 0x68], %f26
        ldd     [%o0 + 0x70], %f28
        ldd     [%o0 + 0x78], %f30
        ld      [%o0 + 0x80], %fsr
        ld      [%o0 + 0x84], %o1
        wr      %o1, %fprs
        wr      %o2, %psr
        nop
        nop
        nop
9:
        retl
        nop
        .size astia_sparc_restore_signal_fp, . - astia_sparc_restore_signal_fp

/*
 * Capture the live register ring, WIM and spill LIFO into a context
 * (context_prepare_fork).  The caller runs with device interrupts masked, so
 * nothing can change the ring between the window reads and the LIFO copy.
 *
 * The ring is read by rotating CWP with WRPSR, which never consults WIM: no
 * window trap can fire and no spill/fill state changes.  The original CWP is
 * restored before returning.  Only %g1-%g5 are touched; %g6/%g7 (callee-saved)
 * and the caller's window stay intact.
 *
 * %o0 = context*.
 */
        .align 4
        .global astia_sparc_capture_ring
        .type astia_sparc_capture_ring, #function
astia_sparc_capture_ring:
        mov     %o0, %g1
        rd      %psr, %g3
        rd      %wim, %g4
        st      %g4, [%g1 + CTX_WIM]
        st      %g3, [%g1 + CTX_PSR]
        /*
         * Mask device interrupts for the duration: a trap taken while CWP is
         * rotated would save and service windows against a ring that is not
         * the running code's.  The saved PSR is restored at the end.
         */
        or      %g3, 0xf00, %g4
        wr      %g4, %psr
        nop
        nop
        nop
        or      %g3, 0xf00, %g3
        mov     0, %g2
1:
        and     %g3, -32, %g4
        or      %g4, %g2, %g4
        wr      %g4, %psr
        nop
        nop
        nop
        sll     %g2, 6, %g4
        add     %g1, %g4, %g4
        add     %g4, CTX_RING, %g4
        st      %l0, [%g4 + 0x00]
        st      %l1, [%g4 + 0x04]
        st      %l2, [%g4 + 0x08]
        st      %l3, [%g4 + 0x0c]
        st      %l4, [%g4 + 0x10]
        st      %l5, [%g4 + 0x14]
        st      %l6, [%g4 + 0x18]
        st      %l7, [%g4 + 0x1c]
        st      %i0, [%g4 + 0x20]
        st      %i1, [%g4 + 0x24]
        st      %i2, [%g4 + 0x28]
        st      %i3, [%g4 + 0x2c]
        st      %i4, [%g4 + 0x30]
        st      %i5, [%g4 + 0x34]
        st      %i6, [%g4 + 0x38]
        st      %i7, [%g4 + 0x3c]
        inc     %g2
        cmp     %g2, 8
        bne     1b
        nop
        /*
         * Copy the active spill LIFO into the context while the ring snapshot
         * still matches it: the copy below must not run after any SAVE or
         * RESTORE that could push or pop an image.  %g3 is reloaded from the
         * saved PSR afterwards, so it carries data here.
         */
        sethi   %hi(active_spill_state), %g4
        ld      [%g4 + %lo(active_spill_state)], %g4
        add     %g1, CTX_SPILL, %g5
        set     SPILL_STATE_WORDS, %g2
2:
        ld      [%g4], %g3
        st      %g3, [%g5]
        add     %g4, 4, %g4
        add     %g5, 4, %g5
        subcc   %g2, 1, %g2
        bnz     2b
        nop
        ld      [%g1 + CTX_PSR], %g3
        wr      %g3, %psr
        nop
        nop
        nop
        retl
        nop
        .size astia_sparc_capture_ring, . - astia_sparc_capture_ring

/*
 * First entry of a forked child.  context_prepare_fork captured the parent's
 * ring, WIM and spill LIFO and staged a trap frame at the top of the child's
 * trap stack, and stored the parent's trap-window CWP in the saved PSR, so
 * this code runs in the parent's trap window.  It hands the frame to the
 * ordinary ring-3 return tail (trap.S) with traps off, exactly as a syscall
 * return would.
 */
        .align 4
        .global astia_sparc_user_fork_entry
        .type astia_sparc_user_fork_entry, #function
astia_sparc_user_fork_entry:
        /*
         * context_prepare_fork has already rebuilt the trap-entry ring in
         * the child context (registers, WIM and spill depths), so this runs
         * in the trap window with the ring exactly as the parent saw it on
         * entry.  Hand the staged frame to the ordinary ring-3 return tail
         * with traps off, exactly as a syscall return would.
         */
        sethi   %hi(astia_sparc_trap_stack_top), %g1
        ld      [%g1 + %lo(astia_sparc_trap_stack_top)], %g1
        sub     %g1, TRAP_LEVEL_BYTES, %g1
        add     %g1, TRAP_CALLEE_BYTES, %g1
        mov     %g1, %l5
        rd      %psr, %g2
        andn    %g2, 0x20, %g2
        wr      %g2, %psr
        nop
        nop
        nop
        sethi   %hi(trap_return_frame), %g1
        jmp     %g1 + %lo(trap_return_frame)
        nop
        .size astia_sparc_user_fork_entry, . - astia_sparc_user_fork_entry

/* Minimal ring-3 probe: one syscall, then spin. */
        .align 4
        .global astia_sparc_user_probe
        .type astia_sparc_user_probe, #function
astia_sparc_user_probe:
        sethi   %hi(0x00001234), %g1
        or      %g1, %lo(0x00001234), %g1
        ta      0x10
1:
        ba      1b
        nop
        .size astia_sparc_user_probe, . - astia_sparc_user_probe

        .section .note.GNU-stack,"",@progbits
