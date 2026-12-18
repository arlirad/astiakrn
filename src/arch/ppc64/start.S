/*
 * QEMU pseries (PAPR) ppc64 bring-up entry.
 *
 * SLOF enters a big-endian ELF64 client through its 32-bit client path: the
 * processor is in 32-bit mode (MSR[SF]=0), translation is off, interrupts are
 * disabled, and the GPRs carry the Open Firmware handoff:
 *
 *   r3 = initrd start, r4 = initrd end, r5 = OF client-interface entry,
 *   r6/r7 = client interface data, r1 = client stack.
 *
 * The first instructions therefore have to be legal in 32-bit mode.  The
 * 64-bit bridge instructions (sldi, mtmsrd with L=1) are available there;
 * after MSR[SF] is set the rest of the stage is ordinary 64-bit code.
 *
 * The stage is linked at 0x400000 and the runner uses kernel-addr=0, so the
 * linked addresses are the runtime addresses and the absolute TOC/global
 * references below are valid.
 */

.section .text.boot, "ax"
.align 2
.global _start
.type _start, @function
_start:
    /* Preserve the SLOF handoff registers across the mode switch. */
    mr 14, 3
    mr 15, 4
    mr 16, 5
    mr 17, 6
    mr 18, 7

    /* Enter 64-bit mode.  r12 is loaded with 1 << 63 through the bridge.
       FP, VEC and VSX stay enabled for the life of the kernel: user threads
       own those registers, and the context switch saves the whole file. */
    mfmsr 11
    lis 12, 0x8000
    sldi 12, 12, 32
    or 11, 11, 12
    ori 11, 11, 0x2000
    oris 11, 11, 0x0280
    mtmsrd 11, 1
    isync

    /* Clear .bss (the stack lives at its end). */
    lis 9, __bss_start@h
    ori 9, 9, __bss_start@l
    lis 10, __bss_end@h
    ori 10, 10, __bss_end@l
    li 0, 0
1:
    cmpld 9, 10
    bge 2f
    std 0, 0(9)
    addi 9, 9, 8
    b 1b
2:

    /* Establish the stage stack. */
    lis 1, __stack_top@h
    ori 1, 1, __stack_top@l
    li 0, 0
    stdu 0, -16(1)

    /* ELFv2 code addresses global data through the TOC pointer. */
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l

    mr 3, 14
    mr 4, 15
    mr 5, 16
    mr 6, 17
    mr 7, 18
    bl astia_ppc64_early_main

3:
    b 3b
.size _start, . - _start
