/*
 * SPARC V8 trap table and common trap entry for the sun4m stage.
 *
 * The V8 trap table has 256 entries of four instructions (16 bytes) each and
 * is selected by TBR: base in bits 31:12, trap type in bits 11:4.  On a trap
 * the hardware advances CWP and writes PC and nPC into %l1 and %l2 of the new
 * window (SPARC V8 manual, section 4.4), which is why the common entry treats
 * those two locals as the return state.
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
        /* 0x07-0x10 have no dedicated entry. */
        .rept 10
        ba      trap_common
        nop
        nop
        nop
        .endr
        /* 0x11-0x1f: external interrupts, handled leaf-only. */
        .rept 15
        ba      irq_entry
        nop
        nop
        nop
        .endr
        /* 0x20-0xff. */
        .rept 224
        ba      trap_common
        nop
        nop
        nop
        .endr

        .section .text, "ax"
        .align 4
        .global trap_common
trap_common:
        /*
         * Frame layout on the interrupted stack.  %i6 of the trap window is
         * the interrupted %o6, so the frame cannot clobber live data.
         */
        sub     %i6, 128, %sp
        st      %g1, [%sp + 0x00]
        st      %g2, [%sp + 0x04]
        st      %g3, [%sp + 0x08]
        st      %g4, [%sp + 0x0c]
        st      %g5, [%sp + 0x10]
        st      %g6, [%sp + 0x14]
        st      %g7, [%sp + 0x18]
        st      %l0, [%sp + 0x1c]
        rd      %tbr, %l4
        st      %l4, [%sp + 0x20]
        st      %l1, [%sp + 0x24]
        st      %l2, [%sp + 0x28]
        rd      %y, %l5
        st      %l5, [%sp + 0x2c]

        mov     %l1, %o0
        mov     %l2, %o1
        mov     %l0, %o2
        mov     %l4, %o3
        call    astia_sparc_trap_dispatch
        nop

        ld      [%sp + 0x00], %g1
        ld      [%sp + 0x04], %g2
        ld      [%sp + 0x08], %g3
        ld      [%sp + 0x0c], %g4
        ld      [%sp + 0x10], %g5
        ld      [%sp + 0x14], %g6
        ld      [%sp + 0x18], %g7
        ld      [%sp + 0x2c], %l5
        wr      %l5, %y
        ld      [%sp + 0x24], %l1
        ld      [%sp + 0x28], %l2
        /*
         * Restore the interrupted PSR (condition codes, PIL, CWP) with traps
         * still disabled, then return: RETT advances CWP and re-enables
         * traps.  An interrupt can be taken after the write; the handler has
         * already acknowledged its source by then.
         */
        ld      [%sp + 0x1c], %l0
        wr      %l0, %psr
        nop
        nop
        nop
        jmp     %l1
        rett    %l2

        .section .note.GNU-stack,"",@progbits
