/*
 * SPARC64 cooperative context switch.
 *
 * Layout (src/arch/sparc64/context.hpp):
 *   0x00 %sp   0x08 %o7
 *   0x10 %l0 .. 0x48 %l7
 *   0x50 %i0 .. 0x88 %i7
 *
 * The switch is a leaf: it never executes SAVE or RESTORE, so the current
 * window is exactly the caller's window.  FLUSHW spills every other window to
 * its own stack first; afterwards CANSAVE=NWINDOWS-2 and CANRESTORE=0, and the
 * fill handler rebuilds the deeper frames when the resumed thread returns.
 * Because no window is rotated here, the caller's %l/%i registers are the only
 * live window state that has to travel with the context.
 */
.equ CONTEXT_SP, 0x00
.equ CONTEXT_PC, 0x08
.equ CONTEXT_L0, 0x10
.equ CONTEXT_L1, 0x18
.equ CONTEXT_L2, 0x20
.equ CONTEXT_L3, 0x28
.equ CONTEXT_L4, 0x30
.equ CONTEXT_L5, 0x38
.equ CONTEXT_L6, 0x40
.equ CONTEXT_L7, 0x48
.equ CONTEXT_I0, 0x50
.equ CONTEXT_I1, 0x58
.equ CONTEXT_I2, 0x60
.equ CONTEXT_I3, 0x68
.equ CONTEXT_I4, 0x70
.equ CONTEXT_I5, 0x78
.equ CONTEXT_I6, 0x80
.equ CONTEXT_I7, 0x88

    .section .text, "ax"
    .balign 4
    .globl context_switch
    .type context_switch, @function
context_switch:
    flushw

    stx   %sp, [%o0 + CONTEXT_SP]
    stx   %o7, [%o0 + CONTEXT_PC]
    stx   %l0, [%o0 + CONTEXT_L0]
    stx   %l1, [%o0 + CONTEXT_L1]
    stx   %l2, [%o0 + CONTEXT_L2]
    stx   %l3, [%o0 + CONTEXT_L3]
    stx   %l4, [%o0 + CONTEXT_L4]
    stx   %l5, [%o0 + CONTEXT_L5]
    stx   %l6, [%o0 + CONTEXT_L6]
    stx   %l7, [%o0 + CONTEXT_L7]
    stx   %i0, [%o0 + CONTEXT_I0]
    stx   %i1, [%o0 + CONTEXT_I1]
    stx   %i2, [%o0 + CONTEXT_I2]
    stx   %i3, [%o0 + CONTEXT_I3]
    stx   %i4, [%o0 + CONTEXT_I4]
    stx   %i5, [%o0 + CONTEXT_I5]
    stx   %i6, [%o0 + CONTEXT_I6]
    stx   %i7, [%o0 + CONTEXT_I7]

    ldx   [%o1 + CONTEXT_SP], %sp
    ldx   [%o1 + CONTEXT_PC], %o7
    ldx   [%o1 + CONTEXT_L0], %l0
    ldx   [%o1 + CONTEXT_L1], %l1
    ldx   [%o1 + CONTEXT_L2], %l2
    ldx   [%o1 + CONTEXT_L3], %l3
    ldx   [%o1 + CONTEXT_L4], %l4
    ldx   [%o1 + CONTEXT_L5], %l5
    ldx   [%o1 + CONTEXT_L6], %l6
    ldx   [%o1 + CONTEXT_L7], %l7
    ldx   [%o1 + CONTEXT_I0], %i0
    ldx   [%o1 + CONTEXT_I1], %i1
    ldx   [%o1 + CONTEXT_I2], %i2
    ldx   [%o1 + CONTEXT_I3], %i3
    ldx   [%o1 + CONTEXT_I4], %i4
    ldx   [%o1 + CONTEXT_I5], %i5
    ldx   [%o1 + CONTEXT_I6], %i6
    ldx   [%o1 + CONTEXT_I7], %i7

    jmpl  %o7 + 8, %g0
    nop
    .size context_switch, .-context_switch

    .section .note.GNU-stack, "", @progbits
