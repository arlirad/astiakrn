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
        /* Enter the window to spill. */
        save
        rd      %wim, %l3
        std     %l0, [%sp + 0x00]
        std     %l2, [%sp + 0x08]
        std     %l4, [%sp + 0x10]
        std     %l6, [%sp + 0x18]
        std     %i0, [%sp + 0x20]
        std     %i2, [%sp + 0x28]
        std     %i4, [%sp + 0x30]
        /* WIM = rotate right by one over the eight implemented windows. */
        sll     %l3, 7, %l2
        srl     %l3, 1, %l3
        wr      %l2, %l3, %wim
        nop
        std     %i6, [%sp + 0x38]
        nop
        nop
        restore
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
