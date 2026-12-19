/*
 * QEMU virt direct ELF entry for the ARMv7-A early boot stage.
 *
 * QEMU treats an ELF -kernel image as bare metal: it jumps to the ELF entry
 * without a firmware reset, so no stack is supplied.  The boot protocol leaves
 * the DTB hint in r2 (and historically r0/r1 from the ARM Linux convention);
 * this entry preserves them, clears .bss, establishes the stage stack and
 * calls the C++ stage entry.  The C++ stage validates the DTB itself instead
 * of trusting the hint.
 */

.syntax unified
.arm
.fpu vfpv3-d16
.section .text.boot, "ax"
.align 4
.global _start
.type _start, %function
_start:
    /*
     * QEMU starts a non-secure AArch32 kernel in HYP mode when EL2 exists
     * (for example with -machine virt,virtualization=on).  ARMv7 forbids
     * CPS/MSR mode changes out of HYP, so leave it through an exception
     * return.  CNTHCTL first grants PL1 access to the physical timer and
     * counter, which the EL1 kernel relies on.  r0-r2 (the boot handoff
     * registers) survive the ERET.
     */
    mrs r3, cpsr
    and r3, r3, #0x1f
    cmp r3, #0x1a
    bne 0f

    mrc p15, 4, r3, c14, c1, 0       /* CNTHCTL */
    orr r3, r3, #3                  /* EL1PCTEN | EL1PCEN */
    mcr p15, 4, r3, c14, c1, 0
    isb

    mov r3, #0x1d3                  /* SVC mode, A/I/F masked */
    msr spsr_cxsf, r3
    adr r3, 0f
    .inst 0xe12ef303                /* msr ELR_hyp, r3 */
    .inst 0xe160006e                /* eret */
0:
    /*
     * Enable VFP/NEON before any code can execute a VFP instruction: grant
     * PL0/PL1 access to CP10/CP11 through CPACR, then set FPEXC.EN so the
     * instructions run instead of trapping.  The kernel is soft-float but
     * the context switch and the signal/fork movers use the register file.
     */
    mrc p15, 0, r3, c1, c0, 2       /* CPACR */
    orr r3, r3, #0x00f00000         /* CP10/CP11 full access */
    mcr p15, 0, r3, c1, c0, 2
    isb
    mov r3, #0x40000000             /* FPEXC.EN */
    vmsr fpexc, r3
    isb

    mov r4, r0
    mov r5, r1
    mov r6, r2

    /* Clear .bss before any C code runs. */
    ldr r1, =__bss_start
    ldr r2, =__bss_end
    mov r3, #0
1:
    cmp r1, r2
    bhs 2f
    str r3, [r1], #4
    b 1b
2:

    /* The stage owns one supervisor stack; IRQ/FIQ/abort modes borrow it
       until the exception entry paths get their own stacks. */
    ldr sp, =__stack_top

    mov r0, r6
    mov r1, r5
    mov r2, r4
    bl astia_armv7_early_main
3:
    wfi
    b 3b
    .ltorg
.size _start, . - _start
