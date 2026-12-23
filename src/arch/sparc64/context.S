/*
 * SPARC64 cooperative context switch.
 *
 * Layout (src/arch/sparc64/context.hpp):
 *   0x00 %sp   0x08 %o7
 *   0x10 %l0 .. 0x48 %l7
 *   0x50 %i0 .. 0x88 %i7
 *
 * The switch is a leaf: it never executes SAVE or RESTORE, so the current
 * window is exactly the caller's window.  FLUSHW spills every other window to
 * its own stack first; afterwards CANSAVE=NWINDOWS-2 and CANRESTORE=0, and the
 * fill handler rebuilds the deeper frames when the resumed thread returns.
 * Because no window is rotated here, the caller's %l/%i registers are the only
 * live window state that has to travel with the context.
 */
.equ CONTEXT_SP, 0x00
.equ CONTEXT_PC, 0x08
.equ CONTEXT_L0, 0x10
.equ CONTEXT_L1, 0x18
.equ CONTEXT_L2, 0x20
.equ CONTEXT_L3, 0x28
.equ CONTEXT_L4, 0x30
.equ CONTEXT_L5, 0x38
.equ CONTEXT_L6, 0x40
.equ CONTEXT_L7, 0x48
.equ CONTEXT_I0, 0x50
.equ CONTEXT_I1, 0x58
.equ CONTEXT_I2, 0x60
.equ CONTEXT_I3, 0x68
.equ CONTEXT_I4, 0x70
.equ CONTEXT_I5, 0x78
.equ CONTEXT_I6, 0x80
.equ CONTEXT_I7, 0x88
.equ CONTEXT_TP, 0x90
.equ CONTEXT_F, 0x98
.equ CONTEXT_FSR, 0x198
.equ CONTEXT_FPRS, 0x1a0
.equ CONTEXT_VALID, 0x1a4
.equ CONTEXT_SPILL, 0x1a8
// These two live after the spill area so the switched layout keeps main's
// offsets (context.hpp pins 0x41e8/0x41f0), past the 13-bit immediate range.
// The fork path materialises the high and low halves into a register before
// adding the context base: HI = value >> 10 (sethi fills bits 31:10) and
// LO = value & 0x3ff, giving 0x10/0x1e8 and 0x10/0x1f0.
.equ CONTEXT_CWP, 0x41e8
.equ CONTEXT_RESTORE, 0x41f0
.equ CONTEXT_CWP_HI, (CONTEXT_CWP >> 10)
.equ CONTEXT_CWP_LO, (CONTEXT_CWP & 0x3ff)
.equ CONTEXT_RESTORE_HI, (CONTEXT_RESTORE >> 10)
.equ CONTEXT_RESTORE_LO, (CONTEXT_RESTORE & 0x3ff)


/*
 * Save/load the V9 floating-point register file (%f0-%f62, %fsr, %fprs).
 * FPRS.FEF gates the moves: it is forced on and the interrupted value is put
 * back afterwards.  \tmp1/\tmp2 must be scratch registers the caller does
 * not need across the macro.
 *
 * The image starts with a `valid` word.  A context that never executed
 * floating point loads a zeroed file instead of the previous thread's
 * registers; the zeroing writes the saved image first, so the very same load
 * sequence hands back zeros.
 */
.macro fpu_save base, tmp1, tmp2
    rd    %fprs, \tmp1
    or    \tmp1, 0x4, \tmp2
    wr    \tmp2, %fprs
    nop
    std   %f0, [\base + CONTEXT_F + 0x000]
    std   %f2, [\base + CONTEXT_F + 0x008]
    std   %f4, [\base + CONTEXT_F + 0x010]
    std   %f6, [\base + CONTEXT_F + 0x018]
    std   %f8, [\base + CONTEXT_F + 0x020]
    std   %f10, [\base + CONTEXT_F + 0x028]
    std   %f12, [\base + CONTEXT_F + 0x030]
    std   %f14, [\base + CONTEXT_F + 0x038]
    std   %f16, [\base + CONTEXT_F + 0x040]
    std   %f18, [\base + CONTEXT_F + 0x048]
    std   %f20, [\base + CONTEXT_F + 0x050]
    std   %f22, [\base + CONTEXT_F + 0x058]
    std   %f24, [\base + CONTEXT_F + 0x060]
    std   %f26, [\base + CONTEXT_F + 0x068]
    std   %f28, [\base + CONTEXT_F + 0x070]
    std   %f30, [\base + CONTEXT_F + 0x078]
    std   %f32, [\base + CONTEXT_F + 0x080]
    std   %f34, [\base + CONTEXT_F + 0x088]
    std   %f36, [\base + CONTEXT_F + 0x090]
    std   %f38, [\base + CONTEXT_F + 0x098]
    std   %f40, [\base + CONTEXT_F + 0x0a0]
    std   %f42, [\base + CONTEXT_F + 0x0a8]
    std   %f44, [\base + CONTEXT_F + 0x0b0]
    std   %f46, [\base + CONTEXT_F + 0x0b8]
    std   %f48, [\base + CONTEXT_F + 0x0c0]
    std   %f50, [\base + CONTEXT_F + 0x0c8]
    std   %f52, [\base + CONTEXT_F + 0x0d0]
    std   %f54, [\base + CONTEXT_F + 0x0d8]
    std   %f56, [\base + CONTEXT_F + 0x0e0]
    std   %f58, [\base + CONTEXT_F + 0x0e8]
    std   %f60, [\base + CONTEXT_F + 0x0f0]
    std   %f62, [\base + CONTEXT_F + 0x0f8]
    stx   %fsr, [\base + CONTEXT_FSR]
    st    \tmp1, [\base + CONTEXT_FPRS]
    mov   1, \tmp2
    st    \tmp2, [\base + CONTEXT_VALID]
    wr    \tmp1, %fprs
.endm

.macro fpu_load base, tmp1, tmp2
    ld    [\base + CONTEXT_VALID], \tmp1
    rd    %fprs, \tmp2
    or    \tmp2, 0x4, \tmp2
    wr    \tmp2, %fprs
    nop
    cmp   \tmp1, 0
    bne   7f
    nop
    /* Never executed FP: clear the image, then load it below. */
    stx   %g0, [\base + CONTEXT_F + 0x000]
    stx   %g0, [\base + CONTEXT_F + 0x008]
    stx   %g0, [\base + CONTEXT_F + 0x010]
    stx   %g0, [\base + CONTEXT_F + 0x018]
    stx   %g0, [\base + CONTEXT_F + 0x020]
    stx   %g0, [\base + CONTEXT_F + 0x028]
    stx   %g0, [\base + CONTEXT_F + 0x030]
    stx   %g0, [\base + CONTEXT_F + 0x038]
    stx   %g0, [\base + CONTEXT_F + 0x040]
    stx   %g0, [\base + CONTEXT_F + 0x048]
    stx   %g0, [\base + CONTEXT_F + 0x050]
    stx   %g0, [\base + CONTEXT_F + 0x058]
    stx   %g0, [\base + CONTEXT_F + 0x060]
    stx   %g0, [\base + CONTEXT_F + 0x068]
    stx   %g0, [\base + CONTEXT_F + 0x070]
    stx   %g0, [\base + CONTEXT_F + 0x078]
    stx   %g0, [\base + CONTEXT_F + 0x080]
    stx   %g0, [\base + CONTEXT_F + 0x088]
    stx   %g0, [\base + CONTEXT_F + 0x090]
    stx   %g0, [\base + CONTEXT_F + 0x098]
    stx   %g0, [\base + CONTEXT_F + 0x0a0]
    stx   %g0, [\base + CONTEXT_F + 0x0a8]
    stx   %g0, [\base + CONTEXT_F + 0x0b0]
    stx   %g0, [\base + CONTEXT_F + 0x0b8]
    stx   %g0, [\base + CONTEXT_F + 0x0c0]
    stx   %g0, [\base + CONTEXT_F + 0x0c8]
    stx   %g0, [\base + CONTEXT_F + 0x0d0]
    stx   %g0, [\base + CONTEXT_F + 0x0d8]
    stx   %g0, [\base + CONTEXT_F + 0x0e0]
    stx   %g0, [\base + CONTEXT_F + 0x0e8]
    stx   %g0, [\base + CONTEXT_F + 0x0f0]
    stx   %g0, [\base + CONTEXT_F + 0x0f8]
7:
    ldd   [\base + CONTEXT_F + 0x000], %f0
    ldd   [\base + CONTEXT_F + 0x008], %f2
    ldd   [\base + CONTEXT_F + 0x010], %f4
    ldd   [\base + CONTEXT_F + 0x018], %f6
    ldd   [\base + CONTEXT_F + 0x020], %f8
    ldd   [\base + CONTEXT_F + 0x028], %f10
    ldd   [\base + CONTEXT_F + 0x030], %f12
    ldd   [\base + CONTEXT_F + 0x038], %f14
    ldd   [\base + CONTEXT_F + 0x040], %f16
    ldd   [\base + CONTEXT_F + 0x048], %f18
    ldd   [\base + CONTEXT_F + 0x050], %f20
    ldd   [\base + CONTEXT_F + 0x058], %f22
    ldd   [\base + CONTEXT_F + 0x060], %f24
    ldd   [\base + CONTEXT_F + 0x068], %f26
    ldd   [\base + CONTEXT_F + 0x070], %f28
    ldd   [\base + CONTEXT_F + 0x078], %f30
    ldd   [\base + CONTEXT_F + 0x080], %f32
    ldd   [\base + CONTEXT_F + 0x088], %f34
    ldd   [\base + CONTEXT_F + 0x090], %f36
    ldd   [\base + CONTEXT_F + 0x098], %f38
    ldd   [\base + CONTEXT_F + 0x0a0], %f40
    ldd   [\base + CONTEXT_F + 0x0a8], %f42
    ldd   [\base + CONTEXT_F + 0x0b0], %f44
    ldd   [\base + CONTEXT_F + 0x0b8], %f46
    ldd   [\base + CONTEXT_F + 0x0c0], %f48
    ldd   [\base + CONTEXT_F + 0x0c8], %f50
    ldd   [\base + CONTEXT_F + 0x0d0], %f52
    ldd   [\base + CONTEXT_F + 0x0d8], %f54
    ldd   [\base + CONTEXT_F + 0x0e0], %f56
    ldd   [\base + CONTEXT_F + 0x0e8], %f58
    ldd   [\base + CONTEXT_F + 0x0f0], %f60
    ldd   [\base + CONTEXT_F + 0x0f8], %f62
    ldx   [\base + CONTEXT_FSR], %fsr
    ld    [\base + CONTEXT_FPRS], \tmp2
    /* FEF always comes back set, every other bit exactly as saved: %fprs is
       privileged, so a user image can never legitimately carry FEF=0, and
       the dirty bits are hardware-owned with no lazy switching to honour.
       (saved & ~FEF) | FEF is the same as saved | FEF. */
    or    \tmp2, 0x4, \tmp2
    wr    \tmp2, %fprs
.endm

    .section .text, "ax"
    .balign 4
    .globl context_switch
    .type context_switch, @function
context_switch:
    flushw

    stx   %sp, [%o0 + CONTEXT_SP]
    stx   %o7, [%o0 + CONTEXT_PC]
    stx   %l0, [%o0 + CONTEXT_L0]
    stx   %l1, [%o0 + CONTEXT_L1]
    stx   %l2, [%o0 + CONTEXT_L2]
    stx   %l3, [%o0 + CONTEXT_L3]
    stx   %l4, [%o0 + CONTEXT_L4]
    stx   %l5, [%o0 + CONTEXT_L5]
    stx   %l6, [%o0 + CONTEXT_L6]
    stx   %l7, [%o0 + CONTEXT_L7]
    stx   %i0, [%o0 + CONTEXT_I0]
    stx   %i1, [%o0 + CONTEXT_I1]
    stx   %i2, [%o0 + CONTEXT_I2]
    stx   %i3, [%o0 + CONTEXT_I3]
    stx   %i4, [%o0 + CONTEXT_I4]
    stx   %i5, [%o0 + CONTEXT_I5]
    stx   %i6, [%o0 + CONTEXT_I6]
    stx   %i7, [%o0 + CONTEXT_I7]

    fpu_save %o0, %o2, %o3

    /* Fork-only resume.  context.cpp leaves CONTEXT_RESTORE set when the
       image carries the parent's window: rotate the ring with SAVE until the
       image CWP is current, then canonicalise exactly like the first-entry
       trampoline (astia_sparc64_user_entry) does before `done`.

       SAVE is used because it is the only way to select a window that also
       maintains the ring bookkeeping (CANSAVE/CANRESTORE/WSTATE/OTHERWIN);
       a bare `wrpr %cwp` leaves them describing the old window, and the
       selected window would still hold stale contents after the FLUSHW
       above.  At most one SAVE (the seventh) spills, and the handler reads
       active_spill_state, which points at the incoming context. */
    sethi CONTEXT_RESTORE_HI, %g4
    or    %g4, CONTEXT_RESTORE_LO, %g4
    add   %o1, %g4, %g4
    ldx   [%g4], %g1
    brz   %g1, 1f
    nop

    mov   %o1, %g2
    sethi %hi(active_spill_state), %g1
    or    %g1, %lo(active_spill_state), %g1
    add   %g2, CONTEXT_SPILL, %g3
    stx   %g3, [%g1]

    sethi CONTEXT_CWP_HI, %g4
    or    %g4, CONTEXT_CWP_LO, %g4
    add   %g2, %g4, %g4
    ldx   [%g4], %g5          ! image CWP
    rdpr  %cwp, %g6
    sub   %g6, %g5, %g7
    and   %g7, 7, %g7          ! SAVEs needed to reach it (ring is 8)
2:
    brz   %g7, 3f
    nop
    save  %sp, -176, %sp
    ba    2b
    sub   %g7, 1, %g7
3:
    // Canonical ring, as the first user entry leaves it: the selected window
    // is current, windows above are discarded, deeper frames refill from the
    // spill LIFO on demand.
    wrpr  %g0, 0, %otherwin
    wrpr  %g0, 0, %wstate
    wrpr  %g0, 6, %cansave
    wrpr  %g0, 0, %canrestore
    wrpr  %g0, 7, %cleanwin

    sethi CONTEXT_RESTORE_HI, %g4
    or    %g4, CONTEXT_RESTORE_LO, %g4
    add   %g2, %g4, %g4
    stx   %g0, [%g4]          ! one-shot: ordinary again after this resume

    ldx   [%g2 + CONTEXT_L0], %l0
    ldx   [%g2 + CONTEXT_L1], %l1
    ldx   [%g2 + CONTEXT_L2], %l2
    ldx   [%g2 + CONTEXT_L3], %l3
    ldx   [%g2 + CONTEXT_L4], %l4
    ldx   [%g2 + CONTEXT_L5], %l5
    ldx   [%g2 + CONTEXT_L6], %l6
    ldx   [%g2 + CONTEXT_L7], %l7
    ldx   [%g2 + CONTEXT_I0], %i0
    ldx   [%g2 + CONTEXT_I1], %i1
    ldx   [%g2 + CONTEXT_I2], %i2
    ldx   [%g2 + CONTEXT_I3], %i3
    ldx   [%g2 + CONTEXT_I4], %i4
    ldx   [%g2 + CONTEXT_I5], %i5
    ldx   [%g2 + CONTEXT_I6], %i6
    ldx   [%g2 + CONTEXT_I7], %i7

    fpu_load %g2, %g4, %g5

    ldx   [%g2 + CONTEXT_SP], %o6
    ldx   [%g2 + CONTEXT_PC], %g3
    jmp   %g3 + 8
    nop

1:
    ldx   [%o1 + CONTEXT_SP], %sp
    ldx   [%o1 + CONTEXT_PC], %o7
    ldx   [%o1 + CONTEXT_L0], %l0
    ldx   [%o1 + CONTEXT_L1], %l1
    ldx   [%o1 + CONTEXT_L2], %l2
    ldx   [%o1 + CONTEXT_L3], %l3
    ldx   [%o1 + CONTEXT_L4], %l4
    ldx   [%o1 + CONTEXT_L5], %l5
    ldx   [%o1 + CONTEXT_L6], %l6
    ldx   [%o1 + CONTEXT_L7], %l7
    ldx   [%o1 + CONTEXT_I0], %i0
    ldx   [%o1 + CONTEXT_I1], %i1
    ldx   [%o1 + CONTEXT_I2], %i2
    ldx   [%o1 + CONTEXT_I3], %i3
    ldx   [%o1 + CONTEXT_I4], %i4
    ldx   [%o1 + CONTEXT_I5], %i5
    ldx   [%o1 + CONTEXT_I6], %i6
    ldx   [%o1 + CONTEXT_I7], %i7

    fpu_load %o1, %o2, %o3

    /* Point the window spill LIFO at the incoming context.  The FLUSHW
       above already pushed the outgoing windows into the old state. */
    sethi %hi(active_spill_state), %g1
    or    %g1, %lo(active_spill_state), %g1
    add   %o1, CONTEXT_SPILL, %g2
    stx   %g2, [%g1]

    jmpl  %o7 + 8, %g0
    nop
    .size context_switch, .-context_switch

/*
 * Capture the live floating-point file into a context (fork inheritance,
 * astiakrn#1172).  The caller runs in a trap on the thread whose file is
 * being captured; FPRS.FEF is handled by fpu_save.  %o0 = context*.
 */
    .balign 4
    .globl astia_sparc64_context_snapshot_fp
    .type astia_sparc64_context_snapshot_fp, @function
astia_sparc64_context_snapshot_fp:
    fpu_save %o0, %o1, %o2
    retl
    nop
    .size astia_sparc64_context_snapshot_fp, . - astia_sparc64_context_snapshot_fp

/*
 * First user entry.  context_prepare_user points %o7 here (minus 8) and
 * stashes the user entry in %i0 and the user stack top in %i1, plus the
 * initial argument registers in %i2/%i3.  The context switch restores this
 * window and jumps, so this runs in kernel mode at TL=0.
 *
 * `done` is the V9 trap return: it restores PSTATE and CWP from TSTATE and
 * jumps to TNPC, decrementing TL.  Take trap level 1 first - the state slot
 * `done` reads is the one `wrpr %tstate` writes at the same level - then
 * return to user mode with PRIV clear.  CWP is not rotated, so the window
 * this trampoline runs in is the window the user starts in.
 */
    .balign 4
    .globl astia_sparc64_user_entry
    .type astia_sparc64_user_entry, @function
astia_sparc64_user_entry:
    sub   %i1, 0x7ff, %o6      ! user stack pointer (64-bit ABI: 2047 bias)
    mov   %i2, %o0            ! first argument
    mov   %i3, %o1            ! second argument
    mov   %i0, %g1            ! user entry point

    wrpr  %g0, 1, %tl
    sub   %g1, 4, %g2
    wrpr  %g2, %tpc
    wrpr  %g1, %tnpc

    /* Install the userspace thread pointer.  This trampoline runs at TL=0,
       so the normal globals are already the caller's bank - write %g7
       directly (flipping PSTATE.AG here would switch away from it). */
    mov   %i4, %g7

    /* The window ring carries kernel frames into user mode; start the
       user context from a clean state so spills only ever save windows
       whose %o6 is a real (biased) stack pointer. */
    wrpr  %g0, 0, %otherwin
    wrpr  %g0, 0, %wstate
    wrpr  %g0, 6, %cansave
    wrpr  %g0, 0, %canrestore
    wrpr  %g0, 7, %cleanwin

    /* Scrub the window the user inherits.  SAVE initializes only %i from the
       caller's %o; %l and the rest are never written, so kernel leftovers
       (ring/TSB addresses) would otherwise surface in userspace. */
    mov   %g0, %l0
    mov   %g0, %l1
    mov   %g0, %l2
    mov   %g0, %l3
    mov   %g0, %l4
    mov   %g0, %l5
    mov   %g0, %l6
    mov   %g0, %l7
    mov   %g0, %i0
    mov   %g0, %i1
    mov   %g0, %i2
    mov   %g0, %i3
    mov   %g0, %i4
    mov   %g0, %i5
    mov   %g0, %i6
    mov   %g0, %i7
    mov   %g0, %o2
    mov   %g0, %o3
    mov   %g0, %o4
    mov   %g0, %o5
    mov   %g0, %o7
    /* The globals are not saved by a context switch either: clear the ones
       the trampoline no longer needs. */
    mov   %g0, %g4
    mov   %g0, %g5
    mov   %g0, %g6

    rdpr  %pstate, %g3
    andn  %g3, 0x7, %g3       ! AG, IE, PRIV
    or    %g3, 0x2, %g3       ! IE on for userspace
    rdpr  %cwp, %g2
    sllx  %g3, 8, %g3
    or    %g3, %g2, %g3
    wrpr  %g3, %tstate
    done                     ! TL 1 -> 0, PRIV = 0, PC = TNPC
    nop
    .size astia_sparc64_user_entry, . - astia_sparc64_user_entry

/*
 * Install the userspace thread pointer (%g7) from the execve return path.
 * The caller runs at TL=1, where %g1-%g7 are the alternate globals (AG1) and
 * the user's globals live in AG0: flip PSTATE.AG around the write.  Only
 * window registers (%o0/%o1) are used across the flip, so no register of
 * either bank is clobbered.
 */
    .balign 4
    .globl astia_sparc64_set_user_tp
    .type astia_sparc64_set_user_tp, @function
astia_sparc64_set_user_tp:
    rdpr  %pstate, %o1
    xor   %o1, 1, %o1
    wrpr  %o1, %g0, %pstate
    mov   %o0, %g7
    rdpr  %pstate, %o1
    xor   %o1, 1, %o1
    wrpr  %o1, %g0, %pstate
    retl
    nop
    .size astia_sparc64_set_user_tp, . - astia_sparc64_set_user_tp

/*
 * Signal-context FP extension (include/arch/sparc64/.../signal_context.h):
 * the versioned tail after the frozen 0xf8-byte base frame.
 */
.equ SIGNAL_FP,         0xf8
.equ SIGNAL_FP_FSR,     0x1f8
.equ SIGNAL_FP_FPRS,    0x200
.equ SIGNAL_FP_VERSION, 0x204

/*
 * Capture the live floating-point file into a signal-context FP extension
 * (astia_sparc64_signal_fp_t).  %o0 = astia_sparc64_signal_fp_t*.
 * FPRS.FEF is forced on for the moves and the interrupted value is put
 * back afterwards.
 */
    .balign 4
    .globl astia_sparc64_capture_signal_fp
    .type astia_sparc64_capture_signal_fp, @function
astia_sparc64_capture_signal_fp:
    rd    %fprs, %o1
    or    %o1, 0x4, %o2
    wr    %o2, %fprs
    nop
    std   %f0, [%o0 + 0x000]
    std   %f2, [%o0 + 0x008]
    std   %f4, [%o0 + 0x010]
    std   %f6, [%o0 + 0x018]
    std   %f8, [%o0 + 0x020]
    std   %f10, [%o0 + 0x028]
    std   %f12, [%o0 + 0x030]
    std   %f14, [%o0 + 0x038]
    std   %f16, [%o0 + 0x040]
    std   %f18, [%o0 + 0x048]
    std   %f20, [%o0 + 0x050]
    std   %f22, [%o0 + 0x058]
    std   %f24, [%o0 + 0x060]
    std   %f26, [%o0 + 0x068]
    std   %f28, [%o0 + 0x070]
    std   %f30, [%o0 + 0x078]
    std   %f32, [%o0 + 0x080]
    std   %f34, [%o0 + 0x088]
    std   %f36, [%o0 + 0x090]
    std   %f38, [%o0 + 0x098]
    std   %f40, [%o0 + 0x0a0]
    std   %f42, [%o0 + 0x0a8]
    std   %f44, [%o0 + 0x0b0]
    std   %f46, [%o0 + 0x0b8]
    std   %f48, [%o0 + 0x0c0]
    std   %f50, [%o0 + 0x0c8]
    std   %f52, [%o0 + 0x0d0]
    std   %f54, [%o0 + 0x0d8]
    std   %f56, [%o0 + 0x0e0]
    std   %f58, [%o0 + 0x0e8]
    std   %f60, [%o0 + 0x0f0]
    std   %f62, [%o0 + 0x0f8]
    stx   %fsr, [%o0 + 0x100]
    st    %o1, [%o0 + 0x108]
    mov   1, %o3
    st    %o3, [%o0 + 0x10c]
    wr    %o1, %fprs
    retl
    nop
    .size astia_sparc64_capture_signal_fp, . - astia_sparc64_capture_signal_fp

/*
 * Install a saved signal-context FP extension.  %o0 = const void* context
 * storage (astia_sparc64_signal_context_v2_t*).  A zero or unknown version
 * means the frame predates the extension (or the handler rewrote it): the
 * live file is left alone.  FPRS.FEF is forced on while the file is moved
 * and the saved FPRS is written back last.
 */
    .balign 4
    .globl astia_sparc64_restore_signal_fp
    .type astia_sparc64_restore_signal_fp, @function
astia_sparc64_restore_signal_fp:
    ld    [%o0 + SIGNAL_FP_VERSION], %o1
    cmp   %o1, 1
    bne   9f
    nop
    rd    %fprs, %o2
    or    %o2, 0x4, %o3
    wr    %o3, %fprs
    nop
    ldd   [%o0 + SIGNAL_FP + 0x000], %f0
    ldd   [%o0 + SIGNAL_FP + 0x008], %f2
    ldd   [%o0 + SIGNAL_FP + 0x010], %f4
    ldd   [%o0 + SIGNAL_FP + 0x018], %f6
    ldd   [%o0 + SIGNAL_FP + 0x020], %f8
    ldd   [%o0 + SIGNAL_FP + 0x028], %f10
    ldd   [%o0 + SIGNAL_FP + 0x030], %f12
    ldd   [%o0 + SIGNAL_FP + 0x038], %f14
    ldd   [%o0 + SIGNAL_FP + 0x040], %f16
    ldd   [%o0 + SIGNAL_FP + 0x048], %f18
    ldd   [%o0 + SIGNAL_FP + 0x050], %f20
    ldd   [%o0 + SIGNAL_FP + 0x058], %f22
    ldd   [%o0 + SIGNAL_FP + 0x060], %f24
    ldd   [%o0 + SIGNAL_FP + 0x068], %f26
    ldd   [%o0 + SIGNAL_FP + 0x070], %f28
    ldd   [%o0 + SIGNAL_FP + 0x078], %f30
    ldd   [%o0 + SIGNAL_FP + 0x080], %f32
    ldd   [%o0 + SIGNAL_FP + 0x088], %f34
    ldd   [%o0 + SIGNAL_FP + 0x090], %f36
    ldd   [%o0 + SIGNAL_FP + 0x098], %f38
    ldd   [%o0 + SIGNAL_FP + 0x0a0], %f40
    ldd   [%o0 + SIGNAL_FP + 0x0a8], %f42
    ldd   [%o0 + SIGNAL_FP + 0x0b0], %f44
    ldd   [%o0 + SIGNAL_FP + 0x0b8], %f46
    ldd   [%o0 + SIGNAL_FP + 0x0c0], %f48
    ldd   [%o0 + SIGNAL_FP + 0x0c8], %f50
    ldd   [%o0 + SIGNAL_FP + 0x0d0], %f52
    ldd   [%o0 + SIGNAL_FP + 0x0d8], %f54
    ldd   [%o0 + SIGNAL_FP + 0x0e0], %f56
    ldd   [%o0 + SIGNAL_FP + 0x0e8], %f58
    ldd   [%o0 + SIGNAL_FP + 0x0f0], %f60
    ldd   [%o0 + SIGNAL_FP + 0x0f8], %f62
    ldx   [%o0 + SIGNAL_FP_FSR], %fsr
    ld    [%o0 + SIGNAL_FP_FPRS], %o3
    /* FPRS policy: FEF always comes back set, every other bit exactly as
       saved.  %fprs is privileged, so a user image can never legitimately
       carry FEF=0, and the dirty bits are hardware-owned with no lazy FP
       switching to honour.  (saved & ~FEF) | FEF is saved | FEF. */
    or    %o3, 0x4, %o3
    wr    %o3, %fprs
9:
    retl
    nop
    .size astia_sparc64_restore_signal_fp, . - astia_sparc64_restore_signal_fp

    .section .note.GNU-stack, "", @progbits
