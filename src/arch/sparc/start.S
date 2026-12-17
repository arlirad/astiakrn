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
         * Flush the window ring from a scratch depth: seven saves write a
         * fresh %o6 into every other window, and seven restores return.  The
         * spill handler later stores each window at that seeded address, so
         * it can never overwrite a live frame.  No traps are taken because
         * the window mask is still zero.
         */
        wr      %g0, %wim
        nop
        nop
        nop
        set     __stack_top, %sp
        sethi   %hi(0x4000), %g1
        or      %g1, %lo(0x4000), %g1
        sub     %sp, %g1, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
        save    %sp, -96, %sp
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
