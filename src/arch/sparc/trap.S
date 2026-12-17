/*
 * SPARC V8 trap table and common trap entry for the sun4m stage.
 *
 * The V8 trap table has 256 entries of four instructions (16 bytes) each and
 * is selected by TBR: base in bits 31:12, trap type in bits 11:4.  On a trap
 * the hardware advances CWP and writes PC and nPC into %l1 and %l2 of the new
 * window (SPARC V8 manual, section 4.4), which is why the common entry treats
 * those two locals as the return state.
 *
 * A trap handler runs with traps disabled, and this platform's emulation
 * refuses a nested window overflow from that state, so the C dispatcher
 * reached from here must stay shallow: it gets at most as many free windows
 * as the interrupted call chain was deep.  Interrupt and fatal handlers only
 * call leaf code, and window overflow/underflow have their own handlers.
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
        .rept 249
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
         * Frame on the interrupted stack: %i6 of the trap window is the
         * interrupted %o6.  The globals and the ring state are saved here
         * because the C dispatcher is allowed to clobber them.
         */
        rd      %psr, %l0
        rd      %tbr, %l3
        sub     %i6, 128, %sp
        st      %g1, [%sp + 0x00]
        st      %g2, [%sp + 0x04]
        st      %g3, [%sp + 0x08]
        st      %g4, [%sp + 0x0c]
        st      %g5, [%sp + 0x10]
        st      %g6, [%sp + 0x14]
        st      %g7, [%sp + 0x18]
        st      %l0, [%sp + 0x1c]
        st      %l3, [%sp + 0x20]
        st      %l1, [%sp + 0x24]
        st      %l2, [%sp + 0x28]
        rd      %y, %l4
        st      %l4, [%sp + 0x2c]
        rd      %wim, %l4
        st      %l4, [%sp + 0x34]
        st      %i6, [%sp + 0x30]
        /* Keep C dispatch from taking a nested overflow with ET=0. The
           complete window flush is the next step; this makes the bounded
           handler's free-window budget explicit for the generic graph. */
        wr      %g0, %wim
        nop
        nop
        nop

        mov     %l1, %o0
        mov     %l2, %o1
        mov     %l0, %o2
        mov     %l3, %o3
        call    astia_sparc_trap_dispatch
        nop

        ld      [%sp + 0x00], %g1
        ld      [%sp + 0x04], %g2
        ld      [%sp + 0x08], %g3
        ld      [%sp + 0x0c], %g4
        ld      [%sp + 0x10], %g5
        ld      [%sp + 0x14], %g6
        ld      [%sp + 0x18], %g7
        ld      [%sp + 0x2c], %l4
        wr      %l4, %y
        ld      [%sp + 0x34], %l4
        wr      %l4, %wim
        nop
        nop
        nop
        ld      [%sp + 0x24], %l1
        ld      [%sp + 0x28], %l2
        /*
         * A software trap (TA) is a call: resume at the instruction after it
         * by moving the return state one instruction forward.
         */
        ld      [%sp + 0x20], %l3
        srl     %l3, 4, %l3
        and     %l3, 0xff, %l3
        cmp     %l3, 0x80
        bl      1f
        nop
        mov     %l2, %l1
        add     %l2, 4, %l2
1:
        /*
         * Restore the interrupted PSR (condition codes, PIL, CWP) with traps
         * still disabled, then return: RETT advances CWP and re-enables
         * traps.
         */
        ld      [%sp + 0x1c], %l0
        wr      %l0, %psr
        nop
        nop
        nop
        jmp     %l1
        rett    %l2

        .section .note.GNU-stack,"",@progbits
