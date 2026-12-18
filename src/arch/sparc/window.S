/*
 * SPARC V8 register window spill and fill handlers for the sun4m port.
 *
 * WIM keeps exactly one window invalid: the next window a SAVE would enter.
 * A window overflow trap therefore finds the trap window T invalid; the
 * handler enters T-1, spills it, and rotates WIM right so T becomes valid and
 * T-1 becomes the invalid window.  The window underflow handler is the
 * mirror: rotate WIM left, refill the saved window, and return to re-execute
 * the RESTORE.
 *
 * Spilled images never go to [%sp].  Ring 3 owns its %sp and the window words
 * stored there, so the classic store/load through the spilled window's stack
 * was a kernel write to, and a kernel read from, a user-chosen address once
 * the ring wrapped past a user window.  Instead every image is pushed onto a
 * kernel-owned LIFO and popped by the matching fill (context.hpp lays it out:
 * one LIFO per window, depth at the slot base, images at +0x40).  The depth is
 * the incarnation counter - a window can be spilled again before its next
 * fill when the ring wraps inside one C call chain, and a single slot per
 * window would lose the older image.
 *
 * The active LIFO is `active_spill_state`, a pointer maintained by
 * context.S: it is the running context's own spill area, except while a
 * freshly prepared context runs on the live ring, which keeps the previous
 * state in the boot scratch.  start.S seeds the boot scratch during the ring
 * flush.
 */

        .section .text, "ax"
        .align 4

        .include "window_spill.inc"

        .global wof_entry
wof_entry:
        /*
         * The trap window is the invalid one, so its %l registers are dead
         * (only %l1/%l2 carry PC/nPC).  Stash the interrupted globals we use,
         * rotate WIM right, then enter and spill the window below.
         */
        mov     %g1, %l4
        mov     %g2, %l5
        mov     %g3, %l6
        rd      %wim, %g1
        sll     %g1, 7, %g2
        srl     %g1, 1, %g1
        or      %g2, %g1, %g1
        save
        spill_push
        restore
        mov     %l6, %g3
        mov     %l5, %g2
        mov     %l4, %g1
        ring_fault_check astia_sparc_ring_kernel_fault
        jmp     %l1
        rett    %l2

        .global wuf_entry
wuf_entry:
        /*
         * The trap window is T-2, a dead callee frame, so its %l registers
         * are scratch.  Rotate WIM left, enter the saved window, pop its
         * image, and return to the RESTORE that will re-enter it.
         */
        rd      %wim, %l3
        sll     %l3, 1, %l4
        srl     %l3, 7, %l5
        wr      %l4, %l5, %wim
        nop
        nop
        nop
        mov     %g2, %l6
        mov     %g3, %l7
        restore
        restore
        spill_pop
        save
        save
        mov     %l7, %g3
        mov     %l6, %g2
        ring_fault_check astia_sparc_ring_kernel_fault
        jmp     %l1
        rett    %l2

        .global astia_sparc_ring_kernel_fault
astia_sparc_ring_kernel_fault:
        sethi   %hi(ring_kernel_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(ring_kernel_message), %g2

        .section .rodata
        .align 4
ring_kernel_message:
        .asciz "\nKERNEL WINDOW RING FAULT\n"

        /*
         * The active spill state: pointer to the running context's spill[0]
         * (context.hpp layout) or to the boot scratch below.  context.S
         * maintains it across switches; start.S points it here.
         */
        .section .bss
        .align 8
        .global active_spill_state
active_spill_state:
        .skip 4

        .align 8
        .global boot_spill_state
boot_spill_state:
        .skip 8 * SPILL_SLOT_STRIDE

        /// Set when a spill slot overflowed or underflowed; consumed by the
        /// trap handlers to turn a user ring violation into SIGSEGV.
        .align 4
        .global astia_sparc_ring_fault
astia_sparc_ring_fault:
        .skip 4

        .section .note.GNU-stack,"",@progbits
