/*
 * PSCI CPU_ON entry for an ARMv7 secondary CPU.
 *
 * QEMU's PSCI implementation starts an AArch32 secondary at the highest
 * exception level it provides, which on Cortex-A15 with EL2 is HYP.  The
 * physical timer and counter are only reachable from PL1 when CNTHCTL allows
 * it, so the entry grants that while it still runs in HYP, then drops to SVC
 * and installs the per-CPU supervisor stack.
 *
 * r0 carries the context pointer passed to CPU_ON.  Its first field is the
 * stack top and the second the logical CPU index, which goes to TPIDRPRW
 * before any C++ that calls cpu_index() runs.
 */

.syntax unified
.arm
.section .text, "ax"
.align 2
.global astia_armv7_secondary_entry
.type astia_armv7_secondary_entry, %function
astia_armv7_secondary_entry:
    mrs r1, cpsr
    and r1, r1, #0x1f
    cmp r1, #0x1a                   /* HYP mode? */
    bne 1f

    mrc p15, 4, r1, c14, c1, 0       /* CNTHCTL */
    orr r1, r1, #3                  /* EL1PCTEN | EL1PCEN */
    mcr p15, 4, r1, c14, c1, 0

1:
    cpsid i
    cps #0x13                       /* supervisor mode */
    cpsid i

    ldr sp, [r0]                    /* per-CPU SVC stack */
    ldr r1, [r0, #4]                /* logical CPU index */
    mcr p15, 0, r1, c13, c0, 4       /* TPIDRPRW */

    bl astia_armv7_secondary_main

2:
    wfi
    b 2b
.size astia_armv7_secondary_entry, . - astia_armv7_secondary_entry
