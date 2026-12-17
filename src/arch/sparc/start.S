/*
 * QEMU sun4m (SS-5) direct ELF entry for the SPARC V8 early boot stage.
 *
 * QEMU loads the ELF at its PROM-window load address minus 0xf0000000 and
 * OpenBIOS enters the client at the fw_cfg kernel address 0x4000, so this
 * entry runs at its physical identity address.  OpenBIOS hands over the Sun
 * romvec in %o0 and the debug vector in %o1 (see arch/sparc32/switch.S in
 * OpenBIOS); the stage parses that handoff instead of trusting anything else
 * about the firmware state.
 */


/*
 * Seed the boot spill LIFO with the running window's image (depth 1).
 * Clobbers %g1/%g2 and reads %l/%i without touching them.
 */
.macro seed_boot_window
        rd      %psr, %g1
        and     %g1, 0x1f, %g1
        sll     %g1, 12, %g1
        sethi   %hi(boot_spill_state), %g2
        or      %g2, %lo(boot_spill_state), %g2
        add     %g1, %g2, %g1
        mov     1, %g2
        st      %g2, [%g1]
        add     %g1, 0x40, %g1
        std     %l0, [%g1 + 0x00]
        std     %l2, [%g1 + 0x08]
        std     %l4, [%g1 + 0x10]
        std     %l6, [%g1 + 0x18]
        std     %i0, [%g1 + 0x20]
        std     %i2, [%g1 + 0x28]
        std     %i4, [%g1 + 0x30]
        std     %i6, [%g1 + 0x38]
.endm

        .section .text.boot, "ax"
        .align 4
        .global _start
        .type _start, #function
_start:
        /*
         * Keep traps enabled (PSR.ET) but mask every interrupt (PIL 15).
         * Synchronous traps, in particular register window overflow, must
         * still be delivered while the stage sets itself up.
         */
        rd      %psr, %l0
        or      %l0, 0x20, %l0
        or      %l0, 0xf00, %l0
        wr      %l0, %psr
        nop
        nop
        nop

        /* Preserve the handoff registers across stack and bss setup. */
        mov     %o0, %l3
        mov     %o1, %l4

        set     __stack_top, %sp

        /* Zero .bss before any C code runs. */
        set     __bss_start, %g1
        set     __bss_end, %g2
1:
        cmp     %g1, %g2
        bge     2f
        nop
        st      %g0, [%g1]
        add     %g1, 4, %g1
        ba      1b
        nop
2:
        /*
         * The spill LIFO starts in the boot scratch; context.S migrates it
         * into the first switched-out context and then follows the running
         * context.
         */
        sethi   %hi(boot_spill_state), %g1
        or      %g1, %lo(boot_spill_state), %g1
        sethi   %hi(active_spill_state), %g2
        st      %g1, [%g2 + %lo(active_spill_state)]

        /*
         * Flush the window ring from a scratch depth: seven saves write a
         * fresh %o6 into every other window, and seven restores return.  The
         * seeded %o6 keeps each window's frame inside the stage stack while
         * the ring is live.  Each window is also seeded into the boot spill
         * LIFO (depth 1) as it is visited, so an early fill of any window
         * pops a defined image.  No traps are taken because the window mask
         * is still zero.
         */
        wr      %g0, %wim
        nop
        nop
        nop
        set     __stack_top, %sp
        sethi   %hi(0x4000), %g1
        or      %g1, %lo(0x4000), %g1
        sub     %sp, %g1, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        save    %sp, -96, %sp
        seed_boot_window
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        restore %g0, %g0, %g0
        set     __stack_top, %sp

        /* Install the stage trap table before any window can overflow. */
        set     __trap_table, %g1
        wr      %g1, %tbr
        nop
        nop
        nop

        /*
         * Normalize WIM to the single invalid window the ring contract
         * requires: the window the next SAVE would enter.
         */
        rd      %psr, %g1
        and     %g1, 0x1f, %g1
        sub     %g1, 1, %g1
        and     %g1, 7, %g1
        mov     1, %g2
        sll     %g2, %g1, %g2
        wr      %g2, %wim
        nop
        nop
        nop

        mov     %l3, %o0
        mov     %l4, %o1
        call    astia_sparc_early_main
        nop
3:
        ba      3b
        nop
        .size _start, . - _start

        .section .note.GNU-stack,"",@progbits
