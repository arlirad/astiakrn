/*
 * Kernel-owned register-window spill LIFO for SPARC V9 (sun4u port).
 *
 * The spill/fill handlers run at TL>0 in the window being saved or restored.
 * When the window ring has wrapped into a user window its %o6 is the user's
 * %sp, so storing the window at [%sp + 2047] (and loading it back in the
 * fill) is a kernel write/read at a user-chosen address.
 *
 * Instead every image goes to a kernel-owned LIFO, one per window, owned by
 * the running context (context.hpp lays it out: depth[8] at +0, images at
 * +0x40 with a 0x800 stride per window and 0x80 per image).  The depth is
 * the incarnation counter: the ring can wrap and spill a window again
 * before its next fill, so one slot per window is not enough.
 *
 * The handlers run with the firmware MMU, so all accesses use the physical
 * bypass ASI and the active-state pointer (a kernel virtual address) is
 * translated with KERNEL_LOAD_DELTA.
 *
 * Both macros clobber %g1-%g5.  The nested handlers save the alternate
 * globals first, so that is safe there too.
 */

.equ SPILL_IMAGE_BASE,   0x40
.equ SPILL_WINDOW_SHIFT, 11     /* window stride 0x800 */
.equ SPILL_IMAGE_SHIFT,  7      /* image stride 0x80 */
.equ SPILL_CAPACITY,     16

/* %\reg := physical base of the running context's spill state. */
.macro SPILL_STATE reg
    sethi %hi(active_spill_state), \reg
    or    \reg, %lo(active_spill_state), \reg
    sethi %hi(KERNEL_LOAD_DELTA), %g5
    or    %g5, %lo(KERNEL_LOAD_DELTA), %g5
    sub   \reg, %g5, \reg
    ldxa  [\reg] 0x15, \reg
    sub   \reg, %g5, \reg
.endm

/* Redirect the trap return to an unmapped PC after a ring violation: the
   ordinary user fault path then delivers the fault and kills the thread
   instead of the handler continuing with a wrong image.  A kernel ring
   violation parks in the nested handler, which is the documented outcome. */
.macro SPILL_CONTAIN
    wrpr  %g0, %tpc
    mov   4, %g2
    wrpr  %g2, %g0, %tnpc
.endm

.macro SPILL_FLAG
    sethi %hi(spill_ring_fault), %g2
    or    %g2, %lo(spill_ring_fault), %g2
    sethi %hi(KERNEL_LOAD_DELTA), %g3
    or    %g3, %lo(KERNEL_LOAD_DELTA), %g3
    sub   %g2, %g3, %g2
    mov   1, %g3
    stxa  %g3, [%g2] 0x15
.endm

/* Push the current window's l0-l7/i0-i7.  Overflow drops the image. */
.macro SPILL_PUSH
    SPILL_STATE %g1
    rdpr  %cwp, %g3
    sllx  %g3, 3, %g4
    add   %g4, %g1, %g4
    ldxa  [%g4] 0x15, %g2           /* depth */
    cmp   %g2, SPILL_CAPACITY
    bge   9f
    nop
    sllx  %g3, SPILL_WINDOW_SHIFT, %g5
    add   %g5, %g1, %g5
    sllx  %g2, SPILL_IMAGE_SHIFT, %g3
    add   %g3, %g5, %g5
    add   %g5, SPILL_IMAGE_BASE, %g5
    stxa  %l0, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l1, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l2, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l3, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l4, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l5, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l6, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %l7, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i0, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i1, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i2, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i3, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i4, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i5, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i6, [%g5] 0x15
    add   %g5, 8, %g5
    stxa  %i7, [%g5] 0x15
    add   %g2, 1, %g2
    rdpr  %cwp, %g3
    sllx  %g3, 3, %g3
    add   %g3, %g1, %g3
    stxa  %g2, [%g3] 0x15
    /* Debug high-water mark (after the store: %g3/%g4 are dead here and %g5
       holds the last image address, so the delta is recomputed): a leak
       shows as a depth climbing to capacity long before the containment
       redirect fires. */
    sethi %hi(spill_depth_max), %g4
    or    %g4, %lo(spill_depth_max), %g4
    sethi %hi(KERNEL_LOAD_DELTA), %g3
    or    %g3, %lo(KERNEL_LOAD_DELTA), %g3
    sub   %g4, %g3, %g4
    ldxa  [%g4] 0x15, %g3
    cmp   %g2, %g3
    ble   7f
    nop
    stxa  %g2, [%g4] 0x15
7:
    ba    8f
    nop
9:
    /* Record the violation before containing it, so a report can tell a
       leak (depth at capacity) from a one-off. */
    sethi %hi(spill_violation_count), %g3
    or    %g3, %lo(spill_violation_count), %g3
    sub   %g3, %g5, %g3
    ldxa  [%g3] 0x15, %g4
    add   %g4, 1, %g4
    stxa  %g4, [%g3] 0x15
    SPILL_FLAG
    SPILL_CONTAIN
8:
.endm

/* Pop the newest image into the current window.  Empty hands back zeros. */
.macro SPILL_POP
    SPILL_STATE %g1
    rdpr  %cwp, %g3
    sllx  %g3, 3, %g4
    add   %g4, %g1, %g4
    ldxa  [%g4] 0x15, %g2           /* depth */
    cmp   %g2, 0
    bg    9f
    nop
    sethi %hi(spill_violation_count), %g3
    or    %g3, %lo(spill_violation_count), %g3
    sub   %g3, %g5, %g3
    ldxa  [%g3] 0x15, %g4
    add   %g4, 1, %g4
    stxa  %g4, [%g3] 0x15
    SPILL_FLAG
    SPILL_CONTAIN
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
    ba    8f
    nop
9:
    sub   %g2, 1, %g2
    stxa  %g2, [%g4] 0x15
    sllx  %g3, SPILL_WINDOW_SHIFT, %g5
    add   %g5, %g1, %g5
    sllx  %g2, SPILL_IMAGE_SHIFT, %g3
    add   %g3, %g5, %g5
    add   %g5, SPILL_IMAGE_BASE, %g5
    ldxa  [%g5] 0x15, %l0
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l1
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l2
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l3
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l4
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l5
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l6
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %l7
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i0
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i1
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i2
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i3
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i4
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i5
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i6
    add   %g5, 8, %g5
    ldxa  [%g5] 0x15, %i7
8:
.endm
