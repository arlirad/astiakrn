/*
 * Shared kernel-owned window spill LIFO operations (SPARC V8 sun4m port).
 *
 * Included textually by window.S (the trap handlers) and trap.S (the trap
 * entry normalization and the pre-RETT refill), so the push/pop pair has one
 * definition.  context.hpp owns the layout: one spill_slot per window, depth
 * at +0, images at +0x40, newest image at [depth - 1].
 *
 * Both macros clobber %g2/%g3 and expect the caller to be running in the
 * window whose image is pushed or popped (CWP).
 */

.equ SPILL_CAPACITY,    63
.equ SPILL_SLOT_STRIDE,  4096
.equ SPILL_IMAGE_OFFSET, 0x40

/*
 * Push the window just entered by the SAVE above.
 * In:  %g1 = rotated WIM to install.
 * Out: %g1 is consumed, %g2/%g3 are clobbered.
 */
.macro spill_push
        wr      %g1, %wim
        nop
        nop
        nop
        sethi   %hi(active_spill_state), %g2
        ld      [%g2 + %lo(active_spill_state)], %g2
        rd      %psr, %g3
        and     %g3, 0x1f, %g3
        sll     %g3, 12, %g3
        add     %g3, %g2, %g3            /* &slot[CWP] */
        ld      [%g3], %g2              /* depth */
        cmp     %g2, SPILL_CAPACITY
        bgeu    astia_sparc_spill_overflow
        sll     %g2, 6, %g2
        add     %g2, %g3, %g2
        add     %g2, SPILL_IMAGE_OFFSET, %g2
        std     %l0, [%g2 + 0x00]
        std     %l2, [%g2 + 0x08]
        std     %l4, [%g2 + 0x10]
        std     %l6, [%g2 + 0x18]
        std     %i0, [%g2 + 0x20]
        std     %i2, [%g2 + 0x28]
        std     %i4, [%g2 + 0x30]
        std     %i6, [%g2 + 0x38]
        ld      [%g3], %g2
        add     %g2, 1, %g2
        st      %g2, [%g3]
.endm

/*
 * Pop the newest image of the window just entered by the RESTOREs above.
 * Clobbers %g2/%g3 and loads the window's %l0-%l7/%i0-%i7.
 */
.macro spill_pop
        sethi   %hi(active_spill_state), %g2
        ld      [%g2 + %lo(active_spill_state)], %g2
        rd      %psr, %g3
        and     %g3, 0x1f, %g3
        sll     %g3, 12, %g3
        add     %g3, %g2, %g3            /* &slot[CWP] */
        ld      [%g3], %g2              /* depth */
        cmp     %g2, 0
        bleu    astia_sparc_spill_underflow
        sub     %g2, 1, %g2
        st      %g2, [%g3]
        sll     %g2, 6, %g2
        add     %g2, %g3, %g2
        add     %g2, SPILL_IMAGE_OFFSET, %g2
        ldd     [%g2 + 0x00], %l0
        ldd     [%g2 + 0x08], %l2
        ldd     [%g2 + 0x10], %l4
        ldd     [%g2 + 0x18], %l6
        ldd     [%g2 + 0x20], %i0
        ldd     [%g2 + 0x28], %i2
        ldd     [%g2 + 0x30], %i4
        ldd     [%g2 + 0x38], %i6
.endm
