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
.equ CONTEXT_SPILL, 0x1a0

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

    /* Floating-point state.  FEF stays enabled globally (start.S), so the
       plain FP loads/stores are always usable; no lazy switching.  The file
       is 32 doubleword registers (%f0-%f62, 0x08 apart) plus FSR.  FPRS is
       left global: start.S keeps FEF enabled and the port does eager
       switching, so the lazy-switch dirty bits carry no state. */
    std   %f0, [%o0 + CONTEXT_F + 0x000]
    std   %f2, [%o0 + CONTEXT_F + 0x008]
    std   %f4, [%o0 + CONTEXT_F + 0x010]
    std   %f6, [%o0 + CONTEXT_F + 0x018]
    std   %f8, [%o0 + CONTEXT_F + 0x020]
    std   %f10, [%o0 + CONTEXT_F + 0x028]
    std   %f12, [%o0 + CONTEXT_F + 0x030]
    std   %f14, [%o0 + CONTEXT_F + 0x038]
    std   %f16, [%o0 + CONTEXT_F + 0x040]
    std   %f18, [%o0 + CONTEXT_F + 0x048]
    std   %f20, [%o0 + CONTEXT_F + 0x050]
    std   %f22, [%o0 + CONTEXT_F + 0x058]
    std   %f24, [%o0 + CONTEXT_F + 0x060]
    std   %f26, [%o0 + CONTEXT_F + 0x068]
    std   %f28, [%o0 + CONTEXT_F + 0x070]
    std   %f30, [%o0 + CONTEXT_F + 0x078]
    std   %f32, [%o0 + CONTEXT_F + 0x080]
    std   %f34, [%o0 + CONTEXT_F + 0x088]
    std   %f36, [%o0 + CONTEXT_F + 0x090]
    std   %f38, [%o0 + CONTEXT_F + 0x098]
    std   %f40, [%o0 + CONTEXT_F + 0x0a0]
    std   %f42, [%o0 + CONTEXT_F + 0x0a8]
    std   %f44, [%o0 + CONTEXT_F + 0x0b0]
    std   %f46, [%o0 + CONTEXT_F + 0x0b8]
    std   %f48, [%o0 + CONTEXT_F + 0x0c0]
    std   %f50, [%o0 + CONTEXT_F + 0x0c8]
    std   %f52, [%o0 + CONTEXT_F + 0x0d0]
    std   %f54, [%o0 + CONTEXT_F + 0x0d8]
    std   %f56, [%o0 + CONTEXT_F + 0x0e0]
    std   %f58, [%o0 + CONTEXT_F + 0x0e8]
    std   %f60, [%o0 + CONTEXT_F + 0x0f0]
    std   %f62, [%o0 + CONTEXT_F + 0x0f8]
    stx   %fsr, [%o0 + CONTEXT_FSR]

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

    ldd   [%o1 + CONTEXT_F + 0x000], %f0
    ldd   [%o1 + CONTEXT_F + 0x008], %f2
    ldd   [%o1 + CONTEXT_F + 0x010], %f4
    ldd   [%o1 + CONTEXT_F + 0x018], %f6
    ldd   [%o1 + CONTEXT_F + 0x020], %f8
    ldd   [%o1 + CONTEXT_F + 0x028], %f10
    ldd   [%o1 + CONTEXT_F + 0x030], %f12
    ldd   [%o1 + CONTEXT_F + 0x038], %f14
    ldd   [%o1 + CONTEXT_F + 0x040], %f16
    ldd   [%o1 + CONTEXT_F + 0x048], %f18
    ldd   [%o1 + CONTEXT_F + 0x050], %f20
    ldd   [%o1 + CONTEXT_F + 0x058], %f22
    ldd   [%o1 + CONTEXT_F + 0x060], %f24
    ldd   [%o1 + CONTEXT_F + 0x068], %f26
    ldd   [%o1 + CONTEXT_F + 0x070], %f28
    ldd   [%o1 + CONTEXT_F + 0x078], %f30
    ldd   [%o1 + CONTEXT_F + 0x080], %f32
    ldd   [%o1 + CONTEXT_F + 0x088], %f34
    ldd   [%o1 + CONTEXT_F + 0x090], %f36
    ldd   [%o1 + CONTEXT_F + 0x098], %f38
    ldd   [%o1 + CONTEXT_F + 0x0a0], %f40
    ldd   [%o1 + CONTEXT_F + 0x0a8], %f42
    ldd   [%o1 + CONTEXT_F + 0x0b0], %f44
    ldd   [%o1 + CONTEXT_F + 0x0b8], %f46
    ldd   [%o1 + CONTEXT_F + 0x0c0], %f48
    ldd   [%o1 + CONTEXT_F + 0x0c8], %f50
    ldd   [%o1 + CONTEXT_F + 0x0d0], %f52
    ldd   [%o1 + CONTEXT_F + 0x0d8], %f54
    ldd   [%o1 + CONTEXT_F + 0x0e0], %f56
    ldd   [%o1 + CONTEXT_F + 0x0e8], %f58
    ldd   [%o1 + CONTEXT_F + 0x0f0], %f60
    ldd   [%o1 + CONTEXT_F + 0x0f8], %f62
    ldx   [%o1 + CONTEXT_FSR], %fsr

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

    .section .note.GNU-stack, "", @progbits
