/*
 * SPARC V8 cooperative context switch.
 *
 * The C++ side owns the layout (src/arch/sparc/context.hpp):
 *
 *   0x00 %o6 (SP)   0x04 %o7 (return)   0x08 PSR
 *   0x0c %l0 ... 0x28 %l7
 *   0x2c %i0 ... 0x48 %i7
 *
 * context_switch is a leaf routine: no SAVE runs, so %l/%i still belong to
 * the caller's window and %o6/%o7 are the caller's stack and return address.
 * The switch therefore saves exactly the caller's window.  Restoring a
 * different context writes PSR first (changing CWP), then reloads the register
 * window through %g registers, which are global and survive the CWP change.
 * The full window-ring flush is a later milestone; see the header comment.
 */
.equ CTX_SP,  0x00
.equ CTX_O7,  0x04
.equ CTX_PSR, 0x08
.equ CTX_L,   0x0c
.equ CTX_I,   0x2c
.equ CTX_TP,  0x4c

        .section .text, "ax"
        .align 4
        .global context_switch
        .type context_switch, #function
context_switch:
        /* Save the caller's window into *old (%o0). */
        st      %o6, [%o0 + CTX_SP]
        st      %o7, [%o0 + CTX_O7]
        rd      %psr, %o2
        st      %o2, [%o0 + CTX_PSR]
        st      %l0, [%o0 + CTX_L + 0x00]
        st      %l1, [%o0 + CTX_L + 0x04]
        st      %l2, [%o0 + CTX_L + 0x08]
        st      %l3, [%o0 + CTX_L + 0x0c]
        st      %l4, [%o0 + CTX_L + 0x10]
        st      %l5, [%o0 + CTX_L + 0x14]
        st      %l6, [%o0 + CTX_L + 0x18]
        st      %l7, [%o0 + CTX_L + 0x1c]
        st      %i0, [%o0 + CTX_I + 0x00]
        st      %i1, [%o0 + CTX_I + 0x04]
        st      %i2, [%o0 + CTX_I + 0x08]
        st      %i3, [%o0 + CTX_I + 0x0c]
        st      %i4, [%o0 + CTX_I + 0x10]
        st      %i5, [%o0 + CTX_I + 0x14]
        st      %i6, [%o0 + CTX_I + 0x18]
        st      %i7, [%o0 + CTX_I + 0x1c]
        st      %g7, [%o0 + CTX_TP]

        /*
         * Stage the values needed across the CWP change in globals: after
         * wr %psr the %o/%l/%i names refer to the next window.
         */
        mov     %o1, %g1
        ld      [%g1 + CTX_PSR], %g2
        ld      [%g1 + CTX_SP], %g3
        ld      [%g1 + CTX_O7], %g4

        wr      %g2, %psr
        nop
        nop
        nop

        ld      [%g1 + CTX_I + 0x00], %i0
        ld      [%g1 + CTX_I + 0x04], %i1
        ld      [%g1 + CTX_I + 0x08], %i2
        ld      [%g1 + CTX_I + 0x0c], %i3
        ld      [%g1 + CTX_I + 0x10], %i4
        ld      [%g1 + CTX_I + 0x14], %i5
        ld      [%g1 + CTX_I + 0x18], %i6
        ld      [%g1 + CTX_I + 0x1c], %i7
        ld      [%g1 + CTX_L + 0x00], %l0
        ld      [%g1 + CTX_L + 0x04], %l1
        ld      [%g1 + CTX_L + 0x08], %l2
        ld      [%g1 + CTX_L + 0x0c], %l3
        ld      [%g1 + CTX_L + 0x10], %l4
        ld      [%g1 + CTX_L + 0x14], %l5
        ld      [%g1 + CTX_L + 0x18], %l6
        ld      [%g1 + CTX_L + 0x1c], %l7
        ld      [%g1 + CTX_TP], %g7

        mov     %g3, %o6
        jmp     %g4 + 8
        nop
        .size context_switch, . - context_switch

/*
 * First entry of a fresh kernel context.  context_prepare_kernel_entry stores
 * the entry point in %i0 and its argument in %i1 and points %o7 here.  The
 * trampoline is entered by context_switch's `jmp %o7 + 8`, so the return
 * address convention matches a normal call.
 */
        .align 4
        .global astia_sparc_context_entry
        .type astia_sparc_context_entry, #function
astia_sparc_context_entry:
        mov     %i0, %o0
        mov     %i1, %o1
        call    astia_sparc_context_start
        nop
        call    astia_sparc_context_returned
        nop
1:
        ba      1b
        nop
        .size astia_sparc_context_entry, . - astia_sparc_context_entry

/*
 * First user entry.  context_prepare_user_start set PSR.CWP to one below the
 * user window and cleared PSR.PS, so RETT advances into the user window and
 * restores PSR.S from PS (0 = user mode).  %l0 holds the user entry, while
 * this window's %i registers are the user window's %o registers.
 */
        .align 4
        .global astia_sparc_user_entry
        .type astia_sparc_user_entry, #function
astia_sparc_user_entry:
        mov     %l0, %l1
        add     %l1, 4, %l2
        rd      %psr, %g1
        andn    %g1, 0xf00, %g1
        /* RETT is a trap return: PSR.ET must be clear when it executes. */
        andn    %g1, 0x20, %g1
        wr      %g1, %psr
        nop
        nop
        jmp     %l1
        rett    %l2
        .size astia_sparc_user_entry, . - astia_sparc_user_entry

/* Minimal ring-3 probe: one syscall, then spin. */
        .align 4
        .global astia_sparc_user_probe
        .type astia_sparc_user_probe, #function
astia_sparc_user_probe:
        sethi   %hi(0x00001234), %g1
        or      %g1, %lo(0x00001234), %g1
        ta      0x10
1:
        ba      1b
        nop
        .size astia_sparc_user_probe, . - astia_sparc_user_probe

        .section .note.GNU-stack,"",@progbits
