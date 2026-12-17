/*
 * sun4u OpenBIOS entry for the SPARC64 bring-up port.
 *
 * OpenBIOS enters the kernel at 0x40004000 (IMAGE_VIRT_ADDR + 0x4000) with
 * the IEEE 1275 SPARC client interface pointer in %o4.  The port links at
 * that address, so entry code runs at its linked addresses.  The firmware
 * mapping only covers the loaded image, therefore the early stack lives in
 * .text.boot and the handoff registers are parked in .data, both inside the
 * image.  A full bss stack is only used once the port's own MMU mappings
 * exist.
 */
    .section .text.boot, "ax"
    .balign 8
    .globl _start
_start:
    /* Park the OpenBIOS handoff registers before touching %o registers. */
    sethi %hi(handoff_regs), %g1
    or    %g1, %lo(handoff_regs), %g1
    stx   %o0, [%g1 + 0x00]
    stx   %o1, [%g1 + 0x08]
    stx   %o2, [%g1 + 0x10]
    stx   %o3, [%g1 + 0x18]
    stx   %o4, [%g1 + 0x20]
    stx   %o5, [%g1 + 0x28]
    stx   %o6, [%g1 + 0x30]
    stx   %o7, [%g1 + 0x38]

    /* Early stack: same loaded page group as the entry code.  The 64-bit
       SPARC ABI addresses incoming arguments at %fp + STACK_BIAS (2047), so
       %sp starts one bias plus one register save area (128 bytes) below the
       real top: the entry window's save area must stay inside the stack. */
    sethi %hi(early_stack_top), %sp
    or    %sp, %lo(early_stack_top), %sp
    sub   %sp, 0x87f, %sp

    /* MMU-bypass ASI (physical, non-cacheable, side-effect) used by the
       firmware and by the early console. */
    wr    %g0, 0x15, %asi

    /* FPRS.FEF gates every floating-point instruction, and compiler-generated
       code (for example block copies) may use the FP registers.  Enable the
       FPU once for the whole kernel; per-thread FP state is a later concern. */
    wr    %g0, 0x4, %fprs

    /* The firmware enters with interrupts enabled; the bring-up stage owns
       the trap table and MMU entries before it re-enables them. */
    rdpr  %pstate, %g1
    andn  %g1, 0x2, %g1
    wrpr  %g1, %pstate

    /* Make the trap-table and handler pages resident while the firmware's
       own trap table can still service translation misses. */
    call  astia_sparc64_trap_table
    nop
    call  astia_sparc64_handlers_probe
    nop

    call  astia_sparc64_early_main
    nop

    /* early_main never returns; park here if it ever does. */
1:
    ba 1b
    nop

    .balign 8192
    .globl early_stack_bottom
early_stack_bottom:
    .space 0x4000
    .globl early_stack_top
early_stack_top:

    .section .data, "aw"
    .balign 8
    .globl handoff_regs
handoff_regs:
    .xword 0, 0, 0, 0, 0, 0, 0, 0

    .section .note.GNU-stack, "", @progbits
