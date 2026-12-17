/*
 * SPARC V8 trap table and common trap entry for the sun4m stage.
 *
 * The V8 trap table has 256 entries of four instructions (16 bytes) each and
 * is selected by TBR: base in bits 31:12, trap type in bits 11:4.  On a trap
 * the hardware advances CWP and writes PC and nPC into %l1 and %l2 of the new
 * window (SPARC V8 manual, section 4.4), which is why the common entry treats
 * those two locals as the return state.
 *
 * A trap handler normally runs with traps disabled, and this platform's
 * emulation refuses a nested window overflow from that state.  The common
 * entry therefore re-enables synchronous traps at PIL 15 (external
 * interrupts stay masked) around the C dispatcher: window spill/fill are
 * then serviced normally by the handlers in window.S, which is the only way
 * a deep call chain fits in eight windows.  Traps are disabled again before
 * the return state is restored and RETT executes.
 *
 * Ring protocol: exactly one WIM bit is invalid.  The frame base lives in
 * %l5 of the trap window and the saved state is addressed from it.
 */

        .section .trap_table, "ax"
        .align 4096
        .global __trap_table
__trap_table:
        .rept 5
        ba      trap_common
        nop
        nop
        nop
        .endr
        /* 0x05 window overflow: keep %l0/%l3/%l1/%l2 for the handler. */
        rd      %psr, %l0
        rd      %wim, %l3
        ba      wof_entry
        nop
        /* 0x06 window underflow. */
        rd      %psr, %l0
        rd      %wim, %l3
        ba      wuf_entry
        nop
        .rept 250
        ba      trap_common
        nop
        nop
        nop
        .endr

        .section .text, "ax"
        .align 4

/* Store the current window to [%g1] and advance. */
        .global trap_common
trap_common:
        rd      %psr, %l0
        rd      %tbr, %l3
        /* A trap from user mode must not run on the user stack: PSR.PS is
           the interrupted privilege, so user traps take the kernel stack. */
        andcc   %l0, 0x40, %g0
        bnz     1f
        nop
        sethi   %hi(astia_sparc_kernel_stack_top), %l5
        or      %l5, %lo(astia_sparc_kernel_stack_top), %l5
        ba      2f
        nop
1:
        mov     %i6, %l5
2:
        sub     %l5, 128, %l5

        st      %g1, [%l5 + 0x00]
        st      %g2, [%l5 + 0x04]
        st      %g3, [%l5 + 0x08]
        st      %g4, [%l5 + 0x0c]
        st      %g5, [%l5 + 0x10]
        st      %g6, [%l5 + 0x14]
        st      %g7, [%l5 + 0x18]
        st      %l0, [%l5 + 0x1c]
        st      %l3, [%l5 + 0x20]
        st      %l1, [%l5 + 0x24]
        st      %l2, [%l5 + 0x28]
        rd      %y, %l4
        st      %l4, [%l5 + 0x2c]
        st      %i6, [%l5 + 0x30]
        rd      %wim, %l4
        st      %l4, [%l5 + 0x34]

        /*
         * Run the C dispatcher with synchronous traps enabled: window
         * spill/fill are handled normally, which is the only way a deep
         * call chain fits in eight windows.  External interrupts stay
         * masked at PIL 15.
         */
        or      %l0, 0x20, %l4
        or      %l4, 0xf00, %l4
        wr      %l4, %psr
        nop
        nop
        nop

        mov     %l5, %sp
        ld      [%l5 + 0x24], %o0
        ld      [%l5 + 0x28], %o1
        ld      [%l5 + 0x1c], %o2
        ld      [%l5 + 0x20], %o3
        ld      [%l5 + 0x00], %o4
        call    astia_sparc_trap_dispatch
        nop

        /* Traps off again before restoring the trap state. */
        rd      %psr, %l4
        andn    %l4, 0x20, %l4
        wr      %l4, %psr
        nop
        nop
        nop

        /* %l5 still holds the frame base in the trap window. */
        ld      [%l5 + 0x04], %g2
        ld      [%l5 + 0x08], %g3
        ld      [%l5 + 0x0c], %g4
        ld      [%l5 + 0x10], %g5
        ld      [%l5 + 0x14], %g6
        ld      [%l5 + 0x18], %g7
        ld      [%l5 + 0x2c], %l4
        wr      %l4, %y
        ld      [%l5 + 0x34], %l4
        wr      %l4, %wim
        nop
        nop
        nop
        ld      [%l5 + 0x24], %l1
        ld      [%l5 + 0x28], %l2
        /*
         * A software trap (TA) is a call: resume at the instruction after it
         * by moving the return state one instruction forward.
         */
        ld      [%l5 + 0x20], %l3
        srl     %l3, 4, %l3
        and     %l3, 0xff, %l3
        cmp     %l3, 0x80
        bl      3f
        nop
        mov     %l2, %l1
        add     %l2, 4, %l2
3:
        /*
         * Restore the interrupted PSR (condition codes, PIL, CWP) with traps
         * still disabled, then return: RETT advances CWP, restores the
         * supervisor bit from PS and re-enables traps.
         */
        ld      [%l5 + 0x1c], %l0
        ld      [%l5 + 0x00], %g1
        wr      %l0, %psr
        nop
        nop
        nop
        jmp     %l1
        rett    %l2

        .section .bss
        .align 64
trap_spill_area:
        .skip 7 * 64

        .align 16
astia_sparc_kernel_stack:
        .skip 0x10000
        .global astia_sparc_kernel_stack_top
astia_sparc_kernel_stack_top:

        .section .note.GNU-stack,"",@progbits
