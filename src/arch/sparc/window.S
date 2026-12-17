/*
 * SPARC V8 register window spill and fill handlers for the sun4m port.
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
 *
 * A ring-3 window's fill area is its %sp, which user code controls.  The
 * fill handler therefore range-checks it against the user address policy
 * before copying: a bad address must not turn into a supervisor read into
 * the user register file.  The check cannot prove the page is mapped; an
 * in-range but unmapped stack is still fatal, which the kernel-owned spill
 * area in the roadmap would close.  The spill side cannot be classified the
 * same way (a trap from ring 3 may legitimately spill a window whose %sp is a
 * kernel stack), so it stays documented as an open issue instead of being
 * guessed at.
 */

        .section .text, "ax"
        .align 4

/*
 * User address policy (include/astia/arch/sparc/user_layout.hpp): user
 * mappings live in [image_base, address_limit).  The window handlers run
 * with traps disabled and cannot consult the policy, so the bounds are
 * repeated here.
 */
        .equ USER_ADDRESS_FLOOR, 0x40000000
        .equ USER_ADDRESS_LIMIT, 0x70000000

        .global wof_entry
wof_entry:
        /*
         * The trap window is the invalid one and its frame already lives in
         * memory, so its own %l registers are dead.  Stash %g1 in %l4, put
         * WIM in %g1, and enter the window to spill.
         */
        mov     %g1, %l4
        rd      %wim, %g1
        save
        /* WIM = rotate right by one over the eight implemented windows. */
        sll     %g1, 7, %g2
        srl     %g1, 1, %g1
        wr      %g2, %g1, %wim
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
        /*
         * The fill reads the window from [%sp].  For a ring-3 window that is
         * the user's %sp: reject an address outside the user range instead of
         * copying supervisor memory into the user register file.  %l6/%l7 are
         * loaded from the slot below, so they are scratch here.
         */
        rd      %psr, %l6
        andcc   %l6, 0x40, %g0
        bnz     1f
        nop
        sethi   %hi(USER_ADDRESS_FLOOR), %l6
        cmp     %sp, %l6
        blu     fill_fault
        sethi   %hi(USER_ADDRESS_LIMIT), %l7
        cmp     %sp, %l7
        bgeu    fill_fault
        nop
1:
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

fill_fault:
        sethi   %hi(fill_fault_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(fill_fault_message), %g2

        .section .rodata
        .align 4
fill_fault_message:
        .asciz "\nWINDOW FILL ADDRESS FAULT\n"

        .section .note.GNU-stack,"",@progbits
