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
 * The frame and the C stack live in a dedicated trap area, one slice per
 * nesting level, never on the interrupted stack and never at an address a
 * register-window spill can reach: a trap can be taken while its trap window
 * is the invalid window, and the ring then rotates through the trap window
 * during the C dispatch.  The frame is addressed from .bss at return, not
 * through a window register, because the ring may have reloaded that window
 * in the meantime.
 *
 * Ring protocol: exactly one WIM bit is invalid.  Window overflow spills the
 * window below the trap window and rotates WIM right; window underflow
 * rotates WIM left and refills the window above the restore window.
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
        /* 0x07-0xff: the remaining 249 entries complete the 256-entry table. */
        .rept 249
        ba      trap_common
        nop
        nop
        nop
        .endr

        .section .text, "ax"
        .align 4

/*
 * User address policy (include/astia/arch/sparc/user_layout.hpp): user
 * mappings live in [image_base, address_limit).  The window handlers run
 * with traps disabled and cannot consult the policy, so the bounds are
 * repeated here; they only gate the user-window spill/fill paths, whose
 * addresses are ring-3 controlled.
 */
        .equ USER_ADDRESS_FLOOR, 0x40000000
        .equ USER_ADDRESS_LIMIT, 0x70000000

/* One nesting level of the trap area: a 160-byte frame and 64 KiB of C stack. */
        .equ TRAP_NEST_SLICE, 0x10000
        .equ TRAP_MAX_NEST,   3

        .global trap_common
trap_common:
        rd      %psr, %l0
        rd      %tbr, %l3

        /*
         * A trap can be taken while its trap window is the invalid
         * window (the interrupted code was one SAVE away from a window
         * overflow).  Hardware enters that window unconditionally, so
         * normalize first: spill the window below, rotate WIM right, and
         * the trap window becomes valid with the ring invariant intact.
         */
        rd      %wim, %l4
        and     %l0, 0x1f, %l6
        mov     1, %l7
        sll     %l7, %l6, %l7
        andcc   %l4, %l7, %g0
        bz      1f
        nop
        /*
         * The trap window is the invalid one and its frame is already in
         * memory, so its registers are dead.  Stash the interrupted %g1
         * there, compute the rotated WIM in %g1, spill the window below,
         * and recover %g1 after the restore.  The window being spilled is
         * stored before anything reads it back.
         */
        mov     %g1, %l5
        sll     %l4, 7, %g1
        srl     %l4, 1, %l4
        or      %l4, %g1, %g1
        save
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
        mov     %l5, %g1
1:

        /* Reserve this nesting level: depth = trap_nest_depth++. */
        sethi   %hi(trap_nest_depth), %l4
        or      %l4, %lo(trap_nest_depth), %l4
        ld      [%l4], %l6
        cmp     %l6, TRAP_MAX_NEST
        bge     trap_nest_overflow
        nop
        add     %l6, 1, %l7
        st      %l7, [%l4]

        /*
         * Frame = trap_frames + depth * 160.  The frame is a 32-word image
         * plus padding: trap state, the interrupted %o0-%o7 (they are this
         * window's %i0-%i7), the callee-saved window's %l0-%l7 and its
         * %i0-%i7 (the interrupted window's %i snapshot).
         */
        sll     %l6, 7, %l5
        sll     %l6, 5, %l4
        add     %l5, %l4, %l5
        sethi   %hi(trap_frames), %l4
        or      %l4, %lo(trap_frames), %l4
        add     %l4, %l5, %l5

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
        st      %i7, [%l5 + 0x90]
        rd      %wim, %l4
        st      %l4, [%l5 + 0x34]

        /*
         * C stack for this level: the slice top minus a 64-byte gap.  The
         * dispatcher's frames grow down from there; a spill of the trap
         * window lands in the gap, never in the frame.
         */
        sll     %l6, 16, %l4
        sethi   %hi(trap_stack_top), %l7
        or      %l7, %lo(trap_stack_top), %l7
        sub     %l7, %l4, %l7
        sub     %l7, 64, %sp

        /*
         * Syscall entry state.  %i0-%i5 of this window are the caller's
         * %o0-%o5, and %i6/%i7 are its %o6/%o7: save all eight (%o6 is also
         * frame.sp).  For a TA from ring 3 the caller's callee-saved window
         * is CWP+1: enter it, copy %l0-%l7 and %i0-%i7 out, and come back.
         * It is valid because the interrupted code was executing in it; the
         * C dispatch may later spill and refill it, but that preserves its
         * contents through the user stack, so this snapshot is the reliable
         * one.
         */
        st      %i0, [%l5 + 0x38]
        st      %i1, [%l5 + 0x3c]
        st      %i2, [%l5 + 0x40]
        st      %i3, [%l5 + 0x44]
        st      %i4, [%l5 + 0x48]
        st      %i5, [%l5 + 0x4c]

        srl     %l3, 4, %l6
        and     %l6, 0xff, %l6
        cmp     %l6, 0x90
        bne     2f
        nop
        andcc   %l0, 0x40, %g0   /* PSR.PS: set when trapped from supervisor */
        bnz     2f
        nop
        mov     %l5, %g1
        restore
        st      %l0, [%g1 + 0x50]
        st      %l1, [%g1 + 0x54]
        st      %l2, [%g1 + 0x58]
        st      %l3, [%g1 + 0x5c]
        st      %l4, [%g1 + 0x60]
        st      %l5, [%g1 + 0x64]
        st      %l6, [%g1 + 0x68]
        st      %l7, [%g1 + 0x6c]
        st      %i0, [%g1 + 0x70]
        st      %i1, [%g1 + 0x74]
        st      %i2, [%g1 + 0x78]
        st      %i3, [%g1 + 0x7c]
        st      %i4, [%g1 + 0x80]
        st      %i5, [%g1 + 0x84]
        st      %i6, [%g1 + 0x88]
        st      %i7, [%g1 + 0x8c]
        save
2:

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

        ld      [%l5 + 0x24], %o0
        ld      [%l5 + 0x28], %o1
        ld      [%l5 + 0x1c], %o2
        ld      [%l5 + 0x20], %o3
        ld      [%l5 + 0x00], %o4
        mov     %l5, %o5
        call    astia_sparc_trap_dispatch
        nop

        /*
         * Deferred exit boundary: a ring-3 fault may have queued a kill.
         * The C stack is shallow here and the dispatcher has returned, so
         * the process teardown runs outside the fault dispatch itself.
         */
        call    astia_sparc_pending_exit
        nop

        /* Traps off again before restoring the trap state. */
        rd      %psr, %l4
        andn    %l4, 0x20, %l4
        wr      %l4, %psr
        nop
        nop
        nop

        /* Recover this level's frame from .bss: depth is back to entry + 1. */
        sethi   %hi(trap_nest_depth), %l4
        or      %l4, %lo(trap_nest_depth), %l4
        ld      [%l4], %l6
        sub     %l6, 1, %l6
        st      %l6, [%l4]
        sll     %l6, 7, %l5
        sll     %l6, 5, %l4
        add     %l5, %l4, %l5
        sethi   %hi(trap_frames), %l4
        or      %l4, %lo(trap_frames), %l4
        add     %l4, %l5, %l5

        ld      [%l5 + 0x04], %g2
        ld      [%l5 + 0x08], %g3
        ld      [%l5 + 0x0c], %g4
        ld      [%l5 + 0x10], %g5
        ld      [%l5 + 0x14], %g6
        ld      [%l5 + 0x18], %g7
        ld      [%l5 + 0x2c], %l4
        wr      %l4, %y
        ld      [%l5 + 0x24], %l1
        ld      [%l5 + 0x28], %l2
        ld      [%l5 + 0x20], %l3
        srl     %l3, 4, %l3
        and     %l3, 0xff, %l3
        cmp     %l3, 0x80
        bl      3f
        nop
        /*
         * The generic syscall path rewrote the caller-visible registers in
         * the frame: %i0-%i5 are the user's %o0-%o5 (%i0 holds the result)
         * and %i6 is the user stack pointer.
         */
        cmp     %l3, 0x90
        bne     6f
        nop
        ld      [%l5 + 0x38], %i0
        ld      [%l5 + 0x3c], %i1
        ld      [%l5 + 0x40], %i2
        ld      [%l5 + 0x44], %i3
        ld      [%l5 + 0x48], %i4
        ld      [%l5 + 0x4c], %i5
        ld      [%l5 + 0x30], %i6
        ld      [%l5 + 0x90], %i7
6:
        /*
         * A software trap (TA) is a call: resume at the instruction after it
         * by moving the return state one instruction forward.  A ring-3 TA
         * went through the generic dispatcher, which already wrote the final
         * resume state into the frame (and may have moved it, e.g. execve),
         * so it must not be advanced again.
         */
        ld      [%l5 + 0x20], %l6
        srl     %l6, 4, %l6
        and     %l6, 0xff, %l6
        cmp     %l6, 0x90
        bne     9f
        nop
        ld      [%l5 + 0x1c], %l6
        andcc   %l6, 0x40, %g0
        bz      3f
        nop
9:
        mov     %l2, %l1
        add     %l2, 4, %l2
3:
        /*
         * RETT checks the window it will enter (CWP+1) against WIM.  If
         * that window is invalid it must be refilled here: rotate WIM
         * left, enter it, reload it from its stack, and return to the
         * trap window.  Traps are off, so this runs to completion.
         */
        rd      %psr, %l6
        and     %l6, 0x1f, %l6
        add     %l6, 1, %l6
        and     %l6, 7, %l6
        mov     1, %l7
        sll     %l7, %l6, %l7
        rd      %wim, %l4
        andcc   %l4, %l7, %g0
        bz      4f
        nop
        sll     %l4, 1, %l7
        srl     %l4, 7, %l4
        wr      %l7, %l4, %wim
        nop
        nop
        nop
        /*
         * The refill below reads the window from [%i6] in the window RETT
         * will enter (%i6 of this window is that window's %o6).  For a ring-3
         * return that address is user controlled: keep it inside the user
         * policy range so a bad stack cannot leak supervisor words.
         */
        rd      %psr, %l6
        andcc   %l6, 0x40, %g0   /* PSR.PS: set when trapped from supervisor */
        bnz     5f
        nop
        sethi   %hi(USER_ADDRESS_FLOOR), %l6
        cmp     %i6, %l6
        blu     fill_fault
        sethi   %hi(USER_ADDRESS_LIMIT), %l7
        cmp     %i6, %l7
        bgeu    fill_fault
        nop
5:
        restore
        ldd     [%sp + 0x00], %l0
        ldd     [%sp + 0x08], %l2
        ldd     [%sp + 0x10], %l4
        ldd     [%sp + 0x18], %l6
        ldd     [%sp + 0x20], %i0
        ldd     [%sp + 0x28], %i2
        ldd     [%sp + 0x30], %i4
        ldd     [%sp + 0x38], %i6
        save
4:
        /*
         * Ring-3 TA return: install the interrupted user window's
         * callee-saved %l/%i snapshot into CWP+1 before RETT enters it.
         * The window is valid after the refill above.  Enter it with
         * RESTORE, write its registers, and come back with SAVE.  A SAVE
         * that finds the trap window invalid is serviced by wof_entry,
         * which preserves %g1 across the trap but not %l5: reload the
         * return state from %g1 afterwards.
         */
        ld      [%l5 + 0x20], %l6
        srl     %l6, 4, %l6
        and     %l6, 0xff, %l6
        cmp     %l6, 0x90
        bne     7f
        nop
        ld      [%l5 + 0x1c], %l6
        andcc   %l6, 0x40, %g0
        bnz     7f
        nop
        mov     %l5, %g1
        restore
        ld      [%g1 + 0x50], %l0
        ld      [%g1 + 0x54], %l1
        ld      [%g1 + 0x58], %l2
        ld      [%g1 + 0x5c], %l3
        ld      [%g1 + 0x60], %l4
        ld      [%g1 + 0x64], %l5
        ld      [%g1 + 0x68], %l6
        ld      [%g1 + 0x6c], %l7
        ld      [%g1 + 0x70], %i0
        ld      [%g1 + 0x74], %i1
        ld      [%g1 + 0x78], %i2
        ld      [%g1 + 0x7c], %i3
        ld      [%g1 + 0x80], %i4
        ld      [%g1 + 0x84], %i5
        ld      [%g1 + 0x88], %i6
        ld      [%g1 + 0x8c], %i7
        save
        ld      [%g1 + 0x24], %l1
        ld      [%g1 + 0x28], %l2
        ld      [%g1 + 0x1c], %l0
        ld      [%g1 + 0x00], %g1
        ba      8f
        nop
7:
        ld      [%l5 + 0x1c], %l0
        ld      [%l5 + 0x00], %g1
8:
        /*
         * Restore the interrupted PSR (condition codes, PIL, CWP) with traps
         * still disabled, then return: RETT advances CWP, restores the
         * supervisor bit from PS and re-enables traps.
         */
        wr      %l0, %psr
        nop
        nop
        nop
        jmp     %l1
        rett    %l2

/*
 * Trap nesting exhausted: every slice is owned by an outer trap, so reusing
 * one would corrupt its frame and C stack.  A correctly budgeted path cannot
 * get here; report the condition on ttya and power the machine down.
 */
trap_nest_overflow:
        sethi   %hi(trap_nest_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(trap_nest_message), %g2

/*
 * The pre-RETT refill (and the window handlers in window.S) read a ring-3
 * window from the user's %sp.  Report an address outside the user range
 * instead of touching supervisor memory; this never returns.
 */
fill_fault:
        sethi   %hi(fill_fault_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(fill_fault_message), %g2

/*
 * %g2 points at a NUL-terminated message.  Write it straight to the ESCC and
 * power the machine down.  This path never returns, so the interrupted
 * context's %g registers may be clobbered.
 */
        .global astia_sparc_fatal_report
astia_sparc_fatal_report:
        sethi   %hi(0x71100004), %g1
        or      %g1, %lo(0x71100004), %g1
        sethi   %hi(0x71100006), %g5
        or      %g5, %lo(0x71100006), %g5
1:
        ldub    [%g2], %g3
        cmp     %g3, 0
        be      2f
        nop
3:
        ldub    [%g1], %g4
        andcc   %g4, 0x04, %g0
        bz      3b
        nop
        stb     %g3, [%g5]
        ba      1b
        add     %g2, 1, %g2
2:
        sethi   %hi(0x71910000), %g1
        or      %g1, %lo(0x71910000), %g1
        mov     1, %g2
        stb     %g2, [%g1]
4:
        ba      4b
        nop

        .section .rodata
        .align 4
trap_nest_message:
        .asciz "\nTRAP NEST OVERFLOW\n"
fill_fault_message:
        .asciz "\nWINDOW SPILL/FILL ADDRESS FAULT\n"

        .section .bss
        .align 64
trap_nest_depth:
        .skip 4

        .align 64
trap_frames:
        .skip 160 * TRAP_MAX_NEST

        .align 64
trap_stack:
        .skip TRAP_NEST_SLICE * TRAP_MAX_NEST
trap_stack_top:

        .section .note.GNU-stack,"",@progbits
