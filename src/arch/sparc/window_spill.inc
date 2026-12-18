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
 *
 * A push that finds its slot full and a pop that finds it empty are ring
 * violations, not fatal machine errors: they are reachable from ring 3
 * (recursive SAVEs, a hand-driven RESTORE loop) and a user program must
 * neither power the machine off nor be able to read kernel images out of the
 * register file.  The macros therefore never report here; they drop the
 * image (push) or hand back a zeroed window (pop) and raise
 * `astia_sparc_ring_fault`.  The trap handlers turn that flag into a normal
 * user fault (PSR.PS=0) or a kernel report.
 */

.equ SPILL_CAPACITY,    127
.equ SPILL_SLOT_STRIDE,  8192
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
        sll     %g3, 13, %g3
        add     %g3, %g2, %g3            /* &slot[CWP] */
        ld      [%g3], %g2              /* depth */
        cmp     %g2, SPILL_CAPACITY
        blt     9f
        nop
        /* Full: drop this image, flag the ring. */
        sethi   %hi(astia_sparc_ring_fault), %g2
        mov     1, %g3
        ba      8f
        st      %g3, [%g2 + %lo(astia_sparc_ring_fault)]
9:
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
8:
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
        sll     %g3, 13, %g3
        add     %g3, %g2, %g3            /* &slot[CWP] */
        ld      [%g3], %g2              /* depth */
        cmp     %g2, 0
        bg      9f
        nop
        /*
         * Empty: there is no image.  Never load stale (possibly kernel)
         * register data into a window - hand back zeros and flag the ring.
         */
        sethi   %hi(astia_sparc_ring_fault), %g2
        mov     1, %g3
        st      %g3, [%g2 + %lo(astia_sparc_ring_fault)]
        mov     %g0, %l0
        mov     %g0, %l1
        mov     %g0, %l2
        mov     %g0, %l3
        mov     %g0, %l4
        mov     %g0, %l5
        mov     %g0, %l6
        mov     %g0, %l7
        mov     %g0, %i0
        mov     %g0, %i1
        mov     %g0, %i2
        mov     %g0, %i3
        mov     %g0, %i4
        mov     %g0, %i5
        mov     %g0, %i6
        ba      8f
        mov     %g0, %i7
9:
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
8:
.endm

/*
 * Act on a ring fault raised by the macros above.  A user ring (PSR.PS=0) is
 * reset to a defined state - empty LIFO, one invalid window below the trap
 * window - and forced to fault in user mode: the return PC becomes 0, an
 * unmapped address, so the ordinary ring-3 fault path delivers SIGSEGV and
 * kills the thread.  No kernel image is ever handed to the user, and the
 * machine is never powered off by ring-3 activity.  A kernel ring is a
 * kernel bug and is reported.
 * Clobbers %l4-%l7.
 */
.macro ring_fault_check target
        sethi   %hi(astia_sparc_ring_fault), %l7
        ld      [%l7 + %lo(astia_sparc_ring_fault)], %l6
        cmp     %l6, 0
        be      3f
        nop
        st      %g0, [%l7 + %lo(astia_sparc_ring_fault)]
        andcc   %l0, 0x40, %g0
        bnz     \target
        nop
        /* Rebuild a consistent ring: every spill slot empty. */
        sethi   %hi(active_spill_state), %l7
        ld      [%l7 + %lo(active_spill_state)], %l7
        mov     0, %l6
2:
        sll     %l6, 13, %l5
        add     %l5, %l7, %l5
        st      %g0, [%l5]
        add     %l6, 1, %l6
        cmp     %l6, 8
        bne     2b
        nop
        /* One invalid window, immediately below the trap window. */
        rd      %psr, %l4
        and     %l4, 0x1f, %l4
        sub     %l4, 1, %l4
        and     %l4, 7, %l4
        mov     1, %l5
        sll     %l5, %l4, %l5
        wr      %l5, %wim
        nop
        nop
        nop
        mov     %g0, %l1
        mov     4, %l2
3:
.endm
