/*
 * SPARC V8 interrupt trap entry for the sun4m stage.
 *
 * Temporary register window handling on SPARC V8 relies on the window mask
 * invariant, but a trap handler runs with traps disabled, and this platform's
 * emulation refuses a nested window overflow from that state.  The interrupt
 * path is therefore leaf-only: it uses the trap window's locals and globals,
 * acknowledges the source, counts the tick and returns through RETT without a
 * single SAVE.  Deferred work (anything needing C) runs in the interrupted
 * context, not here.
 */

        .section .text, "ax"
        .align 4
        .global irq_entry
irq_entry:
        /* Trap window: %l1 = PC, %l2 = nPC, %l0/%l3-%l7 scratch. */
        rd      %tbr, %l3
        srl     %l3, 4, %l3
        and     %l3, 0xff, %l3
        sub     %l3, 0x10, %l3
        cmp     %l3, 10
        be      irq_timer
        nop
        cmp     %l3, 14
        be      irq_cpu_timer
        nop
        ba      irq_unexpected
        nop

irq_timer:
        /* Slavio system timer: reading the limit clears the condition. */
        sethi   %hi(0x71d10000), %l4
        ld      [%l4], %l5
        sethi   %hi(astia_sparc_timer_ticks), %l6
        ld      [%l6 + %lo(astia_sparc_timer_ticks)], %l7
        add     %l7, 1, %l7
        st      %l7, [%l6 + %lo(astia_sparc_timer_ticks)]
        sethi   %hi(astia_sparc_timer_target), %l6
        ld      [%l6 + %lo(astia_sparc_timer_target)], %l6
        cmp     %l7, %l6
        bge     irq_timer_stop
        nop
        /* Re-arm for the next interval. */
        ba      irq_return
        st      %l5, [%l4]

irq_timer_stop:
        /* Proof window complete: mask the source in the master controller. */
        sethi   %hi(0x71e10000), %l4
        or      %l4, %lo(0x71e10000), %l4
        sethi   %hi(0x00080000), %l5
        ba      irq_return
        st      %l5, [%l4 + 0x0c]

irq_cpu_timer:
        /* Per-CPU timer left running by the firmware: acknowledge and go. */
        sethi   %hi(0x71d00000), %l4
        ba      irq_return
        ld      [%l4], %g0

irq_return:
        jmp     %l1
        rett    %l2

irq_unexpected:
        /* Polled ttya output without touching the window state. */
        sethi   %hi(0x71100004), %l4
        or      %l4, %lo(0x71100004), %l4
        sethi   %hi(0x71100006), %l5
        or      %l5, %lo(0x71100006), %l5
        set     irq_unexpected_text, %l6
1:
        ldub    [%l6], %l7
        cmp     %l7, 0
        be      3f
        nop
2:
        ldub    [%l4], %g1
        and     %g1, 4, %g1
        cmp     %g1, 0
        be      2b
        nop
        stb     %l7, [%l5]
        ba      1b
        inc     %l6
3:
        ba      3b
        nop

        .section .rodata
irq_unexpected_text:
        .asciz "\nASTIA SPARC VIRT BOOT: IRQ UNEXPECTED\n"

        .section .bss
        .align 4
        .global astia_sparc_timer_ticks
astia_sparc_timer_ticks:
        .word 0
        .global astia_sparc_timer_target
astia_sparc_timer_target:
        .word 0

        .section .note.GNU-stack,"",@progbits
