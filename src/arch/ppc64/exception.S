/*
 * PPC64 server exception stubs and the decrementer handler.
 *
 * The classic interrupt vector table is at 0x0 in real mode.  C++ installs a
 * branch to these stubs in each owned entry; the stubs live in the kernel
 * image, which is identity mapped once translation is enabled.
 *
 * A taken interrupt clears MSR[IR|DR] and MSR[EE], so the stubs and the C++
 * fatal reporter run in real mode.  Addresses are therefore physical, and the
 * TOC register r2 is preserved across the interrupt by the hardware.
 */

    .section .text
    .align 2

/* Fatal vector stubs: r3 = classic IVT offset, then the C++ reporter. */
.macro fatal_stub name, vector
    .globl \name
    .type \name, @function
\name:
    li 3, \vector
    b fatal_exception
    .size \name, . - \name
.endm

fatal_stub __ppc64_vector_data_storage, 0x300
fatal_stub __ppc64_vector_instruction_storage, 0x400
fatal_stub __ppc64_vector_external, 0x500
fatal_stub __ppc64_vector_program, 0x700

/*
 * Decrementer: re-arm a bounded number of ticks, then leave MSR[EE] clear in
 * the saved SRR1 so the return drops to the masked context.  The interrupted
 * stack pointer is used to save the registers the handler clobbers; SPRG0 is
 * deliberately not touched because the firmware's hypercall path owns it.
 *
 * Stack frame below the interrupted SP (u64 slots):
 *   16 saved r0, 24 saved r3, 32 saved r9, 72 saved CR.
 * __ppc64_dec_state (u64, native big-endian):
 *   24 handled count, 32 interval, 40 budget.
 */
    .globl __ppc64_decrementer_handler
    .type __ppc64_decrementer_handler, @function
__ppc64_decrementer_handler:
    stdu 1, -80(1)
    std 0, 16(1)
    std 3, 24(1)
    std 9, 32(1)
    mfcr 0
    stw 0, 72(1)

    lis 9, __ppc64_dec_state@h
    ori 9, 9, __ppc64_dec_state@l
    ld 3, 24(9)
    addi 3, 3, 1
    std 3, 24(9)

    ld 0, 40(9)
    cmpld 3, 0
    bge 1f
    ld 3, 32(9)
    mtdec 3
    b 2f
1:
    lis 3, 0x7fff
    ori 3, 3, 0xffff
    mtdec 3
    mfsrr1 3
    li 0, 1
    sldi 0, 0, 15
    andc 3, 3, 0
    mtsrr1 3
2:
    lwz 0, 72(1)
    mtcrf 0xff, 0
    ld 0, 16(1)
    ld 3, 24(1)
    ld 9, 32(1)
    addi 1, 1, 80
    rfid
    .size __ppc64_decrementer_handler, . - __ppc64_decrementer_handler

    .section .bss
    .align 3
    .globl __ppc64_dec_state
__ppc64_dec_state:
    .space 48
