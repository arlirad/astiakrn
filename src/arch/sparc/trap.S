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
 * refuses a nested window overflow from that state.  The common entry
 * therefore spills the whole register ring to a static area, runs the C
 * dispatcher with every window valid, then reloads the ring and returns.
 * Window overflow/underflow slots keep their own handlers and never reach
 * the common entry.
 *
 * Ring protocol: exactly one WIM bit is invalid.  The frame base is kept in
 * %l5 of the trap window, which is never reloaded, so it survives the whole
 * spill/restore excursion.  The C dispatcher may use at most seven windows.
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
        .macro spill_window
        save
        std     %l0, [%g1 + 0x00]
        std     %l2, [%g1 + 0x08]
        std     %l4, [%g1 + 0x10]
        std     %l6, [%g1 + 0x18]
        std     %i0, [%g1 + 0x20]
        std     %i2, [%g1 + 0x28]
        std     %i4, [%g1 + 0x30]
        std     %i6, [%g1 + 0x38]
        add     %g1, 64, %g1
        .endm

/* Reload the current window from [%g1] and advance. */
        .macro fill_window
        save
        ldd     [%g1 + 0x00], %l0
        ldd     [%g1 + 0x08], %l2
        ldd     [%g1 + 0x10], %l4
        ldd     [%g1 + 0x18], %l6
        ldd     [%g1 + 0x20], %i0
        ldd     [%g1 + 0x28], %i2
        ldd     [%g1 + 0x30], %i4
        ldd     [%g1 + 0x38], %i6
        add     %g1, 64, %g1
        .endm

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
         * Move the invalid marker onto the trap window itself.  Rotating the
         * mask right only ever marks already-spilled (dead) windows invalid,
         * so no live window is lost, and the seven spills below then never
         * target the invalid window.
         */
        rd      %wim, %l4
        and     %l0, 0x1f, %l6
        mov     1, %l7
        sll     %l7, %l6, %l7
1:
        andcc   %l4, %l7, %g0
        bnz     2f
        nop
        srl     %l4, 1, %l6
        sll     %l4, 7, %l4
        or      %l4, %l6, %l4
        ba      1b
        nop
2:
        wr      %l4, %wim
        nop
        nop
        nop
        /* Spill the ring: seven saves visit every other window. */
        set     trap_spill_area, %g1
        spill_window
        spill_window
        spill_window
        spill_window
        spill_window
        spill_window
        spill_window
        wr      %g0, %wim
        nop
        nop
        nop
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0

        mov     %l5, %sp
        ld      [%l5 + 0x24], %o0
        ld      [%l5 + 0x28], %o1
        ld      [%l5 + 0x1c], %o2
        ld      [%l5 + 0x20], %o3
        ld      [%l5 + 0x00], %o4
        call    astia_sparc_trap_dispatch
        nop

        /* Reload the ring in the same order it was spilled. */
        set     trap_spill_area, %g1
        fill_window
        fill_window
        fill_window
        fill_window
        fill_window
        fill_window
        fill_window
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0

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
        .skip 0x2000
        .global astia_sparc_kernel_stack_top
astia_sparc_kernel_stack_top:

        .section .note.GNU-stack,"",@progbits
