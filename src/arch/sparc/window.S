/*
 * SPARC V8 register window spill and fill handlers for the sun4m stage.
 *
 * WIM keeps exactly one window invalid: the next window a SAVE would enter.
 * A window overflow trap therefore finds the trap window T invalid; the
 * handler enters T-1, spills it to its stack frame, and rotates WIM right so
 * T becomes valid and T-1 becomes the invalid window.  The window underflow
 * handler is the mirror: rotate WIM left, refill the saved window from the
 * stack, and return to re-execute the RESTORE.
 *
 * Every window's %o6 was seeded with a frame inside the stage stack by the
 * ring flush in start.S, so the spill areas never alias live frames.
 */

        .section .text, "ax"
        .align 4

        .global wof_entry
wof_entry:
        /*
         * %l0-%l7 and %i0-%i7 of this trap window are the registers to
         * spill, so the WIM rotation may not use any of them.  The trap
         * window is the invalid one and its frame is already in memory:
         * its own registers are dead.  Stash the interrupted %g1 in %l4,
         * compute the rotated WIM in %g1, and recover %g1 after the
         * restore.
         */
        mov     %g1, %l4
        rd      %wim, %g1
        sll     %g1, 7, %l5
        srl     %g1, 1, %g1
        or      %g1, %l5, %g1
        /* Enter the window to spill. */
        save
        /* WIM = rotate right by one over the eight implemented windows. */
        wr      %g1, %wim
        nop
        nop
        nop
        std     %l0, [%sp + 0x00]
        std     %l2, [%sp + 0x08]
        std     %l4, [%sp + 0x10]
        std     %l6, [%sp + 0x18]
        std     %i0, [%sp + 0x20]
        std     %i2, [%sp + 0x28]
        std     %i4, [%sp + 0x30]
        std     %i6, [%sp + 0x38]
        restore
        mov     %l4, %g1
        jmp     %l1
        rett    %l2

        .global wuf_entry
wuf_entry:
        /* WIM = rotate left by one over the eight implemented windows. */
        rd      %wim, %l3
        sll     %l3, 1, %l4
        srl     %l3, 7, %l5
        wr      %l4, %l5, %wim
        nop
        nop
        nop
        /* Enter the window to refill. */
        restore
        restore
        ldd     [%sp + 0x00], %l0
        ldd     [%sp + 0x08], %l2
        ldd     [%sp + 0x10], %l4
        ldd     [%sp + 0x18], %l6
        ldd     [%sp + 0x20], %i0
        ldd     [%sp + 0x28], %i2
        ldd     [%sp + 0x30], %i4
        ldd     [%sp + 0x38], %i6
        /* Return to the trap window. */
        save
        save
        jmp     %l1
        rett    %l2

        .section .note.GNU-stack,"",@progbits
