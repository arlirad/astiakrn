/*
 * SPARC V8 trap table and common trap entry for the sun4m port.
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
 * Stack and frame: every trap level runs on its own slice of the thread's
 * dedicated trap stack (context-owned, carried across switches by context.S),
 * never on the interrupted stack.  Each level reserves the top of its slice
 * for a 160-byte frame plus a 96-byte callee area, and the C dispatch grows
 * down from there.  The frame is addressed through the trap stack base at
 * return, not through a window register, because the ring may have reloaded
 * that window in the meantime.  Because the stack belongs to the thread, a
 * thread that exits inside a trap takes its nesting levels with it.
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

        .include "window_spill.inc"

/* Bytes reserved per trap level: the 160-byte frame, the ring snapshot a
 * ring-3 software trap records next to it, and the 96-byte area the C
 * callee's frame bottom may use (64-byte register save area and the 6-word
 * argument area).  Levels are one 32 KiB slice apart on the thread's trap
 * stack; the frame sits TRAP_CALLEE_BYTES above the C stack top of the
 * level. */
        .equ TRAP_FRAME_BYTES,    160
        .equ TRAP_SNAPSHOT_WINDOWS, 8
        .equ TRAP_SNAPSHOT_WIM,    (TRAP_SNAPSHOT_WINDOWS * 16)
        .equ TRAP_SNAPSHOT_DEPTH,  (TRAP_SNAPSHOT_WIM + 1)
        .equ TRAP_SNAPSHOT_WORDS,  (TRAP_SNAPSHOT_WINDOWS * 16 + 1 + 8 + 1)
        .equ TRAP_SNAPSHOT_BYTES,  (TRAP_SNAPSHOT_WORDS * 4)
        .equ TRAP_CALLEE_BYTES,    96
        .equ TRAP_LEVEL_BYTES,    (TRAP_FRAME_BYTES + TRAP_SNAPSHOT_BYTES + TRAP_CALLEE_BYTES)
        .equ TRAP_SLICE_SHIFT,    15
        .equ TRAP_MAX_NEST,       3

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
         * there, compute the rotated WIM in %g1, push the window below onto
         * the kernel spill LIFO, and recover %g1 after the restore.
         */
        mov     %g1, %l5
        sll     %l4, 7, %g1
        srl     %l4, 1, %l4
        or      %l4, %g1, %g1
        mov     %g2, %l6
        mov     %g3, %l7
        save
        spill_push
        restore
        mov     %l7, %g3
        mov     %l6, %g2
        mov     %l5, %g1
1:

        /*
         * A ring fault during normalization: a user ring is turned into a
         * normal user fault (PC 0 is unmapped, reported as an alignment
         * fault), a kernel ring is a kernel bug.
         */
        sethi   %hi(astia_sparc_ring_fault), %l4
        ld      [%l4 + %lo(astia_sparc_ring_fault)], %l6
        cmp     %l6, 0
        be      2f
        nop
        st      %g0, [%l4 + %lo(astia_sparc_ring_fault)]
        andcc   %l0, 0x40, %g0
        bnz     trap_ring_kernel_fault_entry
        nop
        mov     %g0, %l1
        mov     4, %l2
        mov     0x70, %l3
2:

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
         * Each level runs on its own slice of this thread's trap stack, so a
         * nested trap can never reuse the slice an outer level (or a thread
         * exiting inside a trap) is still running on.  The frame sits above
         * the C stack of the slice; the 96 bytes below the frame are the
         * callee's register-save and argument area.
         */
        sethi   %hi(astia_sparc_trap_stack_top), %l4
        ld      [%l4 + %lo(astia_sparc_trap_stack_top)], %l4
        sll     %l6, TRAP_SLICE_SHIFT, %l7
        sub     %l4, %l7, %l4
        sub     %l4, TRAP_LEVEL_BYTES, %sp
        add     %sp, TRAP_CALLEE_BYTES, %l5

        /*
         * Frame: trap state, the interrupted %o0-%o7 (they are this
         * window's %i0-%i7), the callee-saved window's %l0-%l7 and its
         * %i0-%i7 (the interrupted window's %l/%i snapshot).
         */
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

        st      %i0, [%l5 + 0x38]
        st      %i1, [%l5 + 0x3c]
        st      %i2, [%l5 + 0x40]
        st      %i3, [%l5 + 0x44]
        st      %i4, [%l5 + 0x48]
        st      %i5, [%l5 + 0x4c]

        /*
         * The callee-saved snapshot is only meaningful for a trap from user
         * mode.  Clear it first: the frame lives on a reused stack, and a
         * context image must never carry stale registers from whoever ran
         * there before (cross-process disclosure through a signal context).
         */
        st      %g0, [%l5 + 0x50]
        st      %g0, [%l5 + 0x54]
        st      %g0, [%l5 + 0x58]
        st      %g0, [%l5 + 0x5c]
        st      %g0, [%l5 + 0x60]
        st      %g0, [%l5 + 0x64]
        st      %g0, [%l5 + 0x68]
        st      %g0, [%l5 + 0x6c]
        st      %g0, [%l5 + 0x70]
        st      %g0, [%l5 + 0x74]
        st      %g0, [%l5 + 0x78]
        st      %g0, [%l5 + 0x7c]
        st      %g0, [%l5 + 0x80]
        st      %g0, [%l5 + 0x84]
        st      %g0, [%l5 + 0x88]
        st      %g0, [%l5 + 0x8c]

        /*
         * For a ring-3 trap enter the interrupted window (CWP+1) and copy
         * its %l0-%l7 / %i0-%i7: it is the window the interrupted code was
         * executing in, so it is valid, and the C dispatch may spill and
         * refill it (through the kernel LIFO) later.  %g1 carries the frame
         * across the SAVE because wof_entry preserves %g1 but not %l5.
         */
        andcc   %l0, 0x40, %g0
        bnz     3f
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
        mov     %g1, %l5
3:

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

        /*
         * Ring snapshot for a forked child.  The child resumes the ring-3
         * return tail with the parent's trap-entry ring, but the dispatch
         * below overwrites the register file and the spill LIFO on its way
         * through the C call chain.  The LIFO images below the entry depths
         * survive (the dispatch only pushes on top of them), but the window
         * contents do not: a window can be entered without a spill.  Record
         * the whole ring here, at the point the return path expects it, plus
         * WIM and the LIFO depths; context_prepare_fork copies it.
         *
         * Only a ring-3 software trap can lead to fork.  Rotating CWP with
         * WRPSR never consults WIM, device interrupts are masked at PIL 15
         * here, and only %g1-%g5 are touched (%g6/%g7 stay: %g7 is the
         * thread pointer the C dispatch uses).
         */
        andcc   %l0, 0x40, %g0
        bnz     trap_snapshot_done
        nop
        srl     %l3, 4, %g1
        and     %g1, 0xff, %g1
        cmp     %g1, 0x90
        bne     trap_snapshot_done
        nop

        add     %l5, TRAP_FRAME_BYTES, %g1     /* snapshot base */
        rd      %psr, %g5                     /* live PSR to restore */
        mov     0, %g2
trap_snapshot_loop:
        and     %g5, -32, %g4
        or      %g4, %g2, %g4
        wr      %g4, %psr
        nop
        nop
        nop
        sll     %g2, 6, %g4
        add     %g1, %g4, %g4
        st      %l0, [%g4 + 0x00]
        st      %l1, [%g4 + 0x04]
        st      %l2, [%g4 + 0x08]
        st      %l3, [%g4 + 0x0c]
        st      %l4, [%g4 + 0x10]
        st      %l5, [%g4 + 0x14]
        st      %l6, [%g4 + 0x18]
        st      %l7, [%g4 + 0x1c]
        st      %i0, [%g4 + 0x20]
        st      %i1, [%g4 + 0x24]
        st      %i2, [%g4 + 0x28]
        st      %i3, [%g4 + 0x2c]
        st      %i4, [%g4 + 0x30]
        st      %i5, [%g4 + 0x34]
        st      %i6, [%g4 + 0x38]
        st      %i7, [%g4 + 0x3c]
        inc     %g2
        cmp     %g2, TRAP_SNAPSHOT_WINDOWS
        bne     trap_snapshot_loop
        nop
        wr      %g5, %psr
        nop
        nop
        nop
        rd      %wim, %g4
        st      %g4, [%g1 + TRAP_SNAPSHOT_WIM * 4]
        sethi   %hi(active_spill_state), %g4
        ld      [%g4 + %lo(active_spill_state)], %g4
        mov     0, %g2
trap_snapshot_depths:
        sll     %g2, 13, %g3
        ld      [%g4 + %g3], %g3
        sll     %g2, 2, %g5
        add     %g5, %g1, %g5
        st      %g3, [%g5 + TRAP_SNAPSHOT_DEPTH * 4]
        inc     %g2
        cmp     %g2, TRAP_SNAPSHOT_WINDOWS
        bne     trap_snapshot_depths
        nop
trap_snapshot_done:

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
         * the process teardown runs outside the fault dispatch itself.  A
         * thread that exits here abandons its context inside the switch;
         * the per-context depth below is saved by context.S and the dead
         * context is destroyed with the thread.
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

        /*
         * Release this nesting level and recover its frame from the trap
         * stack: %sp is not used because the C chain may have reused the
         * trap window's %o6 when the ring wrapped.
         */
        sethi   %hi(trap_nest_depth), %l4
        or      %l4, %lo(trap_nest_depth), %l4
        ld      [%l4], %l6
        sub     %l6, 1, %l6
        st      %l6, [%l4]
        sethi   %hi(astia_sparc_trap_stack_top), %l5
        ld      [%l5 + %lo(astia_sparc_trap_stack_top)], %l5
        sll     %l6, TRAP_SLICE_SHIFT, %l7
        sub     %l5, %l7, %l5
        sub     %l5, TRAP_LEVEL_BYTES, %l5
        add     %l5, TRAP_CALLEE_BYTES, %l5

        /*
         * Recover this level's frame through %l5.  It is not recomputed from
         * %sp: when the C chain wraps around the ring, this trap window is
         * spilled and later refilled - %l/%i come back from the kernel LIFO
         * but %o6 (the stack pointer) is not part of the image and may have
         * been reused by the C frame that ran here.
         *
         * A forked child enters here directly (astia_sparc_user_fork_entry):
         * it has no dispatch to release, so it supplies %l5 itself and skips
         * the nesting bookkeeping above.
         */
        .global trap_return_frame
trap_return_frame:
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

        /*
         * A software trap (TA) is a call: resume at the instruction after it
         * by moving the return state one instruction forward.  A ring-3 TA
         * went through the generic dispatcher, which already wrote the final
         * resume state into the frame (and may have moved it, e.g. execve),
         * so it must not be advanced again.  Interrupts keep the convention
         * the port has always used (the saved PC is the instruction in
         * flight, resume at nPC); faults resume at the saved PC so the
         * faulted instruction re-executes.
         */
        cmp     %l3, 0x80
        bl      4f
        nop
        cmp     %l3, 0x90
        bne     9f
        nop
        ld      [%l5 + 0x1c], %l6
        andcc   %l6, 0x40, %g0
        bz      4f
        nop
9:
        mov     %l2, %l1
        add     %l2, 4, %l2
4:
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
        bz      5f
        nop
        sll     %l4, 1, %l7
        srl     %l4, 7, %l4
        wr      %l7, %l4, %wim
        nop
        nop
        nop
        /*
         * The refill pops the kernel-owned LIFO image of the window RETT
         * will enter.  %l0/%l3 are dead here (both are reloaded from the
         * frame below), so they carry %g2/%g3 across the pop.
         */
        mov     %g2, %l0
        mov     %g3, %l3
        restore
        spill_pop
        save
        mov     %l3, %g3
        mov     %l0, %g2
        /* An empty pop on the kernel-driven refill path is a kernel bug. */
        sethi   %hi(astia_sparc_ring_fault), %l7
        ld      [%l7 + %lo(astia_sparc_ring_fault)], %l6
        cmp     %l6, 0
        bne     trap_ring_kernel_fault_refill
        nop
5:
        /*
         * Ring-3 return: install the interrupted window's callee-saved
         * register image and the caller-visible %o registers the frame
         * carries.  The frame holds the values to resume with: a syscall
         * result, a signal handler's arguments, or the interrupted values
         * unchanged.  The window is valid after the refill above.  Enter it
         * with RESTORE, write its registers, and come back with SAVE.  A
         * SAVE that finds the trap window invalid is serviced by wof_entry,
         * which preserves %g1 across the trap but not %l5: recover the
         * frame from %g1 afterwards.
         */
        ld      [%l5 + 0x1c], %l6
        andcc   %l6, 0x40, %g0
        bnz     6f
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
        mov     %g1, %l5
        ld      [%l5 + 0x38], %i0
        ld      [%l5 + 0x3c], %i1
        ld      [%l5 + 0x40], %i2
        ld      [%l5 + 0x44], %i3
        ld      [%l5 + 0x48], %i4
        ld      [%l5 + 0x4c], %i5
        ld      [%l5 + 0x30], %i6
        ld      [%l5 + 0x90], %i7
6:
        ld      [%l5 + 0x1c], %l0
        ld      [%l5 + 0x00], %g1

        /*
         * Restore the interrupted PSR (condition codes, CWP) with traps
         * still disabled, then return: RETT advances CWP, restores the
         * supervisor bit from PS and re-enables traps.  Returning to user
         * mode masks PSR.PIL: it is saved user state, but the kernel owns
         * it - a user context must not return with interrupts masked
         * (PIL=15 hangs the single-CPU machine).  PSR.EF is kept: the FPU
         * file is carried by context_switch, and a frame that enables it
         * (the fp-disabled trap handler) must re-execute its instruction
         * with the FPU on.
         */
        andcc   %l0, 0x40, %g0
        bnz     7f
        nop
        andn    %l0, 0xf00, %l0
7:
        wr      %l0, %psr
        nop
        nop
        nop
        jmp     %l1
        rett    %l2

trap_ring_kernel_fault_entry:
        sethi   %hi(trap_ring_entry_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(trap_ring_entry_message), %g2

trap_ring_kernel_fault_refill:
        sethi   %hi(trap_ring_refill_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(trap_ring_refill_message), %g2

/*
 * Trap nesting exhausted: this thread's budget is spent, so reusing a level
 * would corrupt an outer frame and C stack.  A correctly budgeted path cannot
 * get here; report the condition on ttya and power the machine down.
 */
trap_nest_overflow:
        sethi   %hi(trap_nest_message), %g2
        ba      astia_sparc_fatal_report
        or      %g2, %lo(trap_nest_message), %g2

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
trap_ring_entry_message:
        .asciz "\nRING FAULT AT TRAP ENTRY\n"
trap_ring_refill_message:
        .asciz "\nRING FAULT AT TRAP REFILL\n"

        .section .bss
        .align 64
        .global trap_nest_depth
trap_nest_depth:
        .skip 4

        /*
         * The boot thread's trap stack.  Heap contexts get their own from
         * context_create; this one serves the pre-heap contexts (early boot
         * runs them one at a time) and the lifetime of the boot thread.
         */
        .align 64
        .global trap_stack
trap_stack:
        .skip (1 << TRAP_SLICE_SHIFT) * TRAP_MAX_NEST
        .global trap_stack_top
trap_stack_top:

        /* Top of the running thread's trap stack; context.S carries it. */
        .section .data
        .align 4
        .global astia_sparc_trap_stack_top
astia_sparc_trap_stack_top:
        .word trap_stack_top

        .section .note.GNU-stack,"",@progbits
