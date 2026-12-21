/*
 * PSCI CPU_ON entry for an ARMv7 secondary CPU.
 *
 * QEMU's PSCI implementation starts an AArch32 secondary at the highest
 * exception level it provides, which on Cortex-A15 with EL2 is HYP.  ARMv7
 * forbids CPS/MSR mode changes out of HYP, so the entry returns through ERET
 * with SPSR_hyp set to SVC.  While it still runs in HYP it also grants PL1
 * access to the physical timer and counter through CNTHCTL.
 *
 * r0 carries the context pointer passed to CPU_ON.  Its first field is the
 * stack top and the second the logical CPU index; r0-r12 survive the ERET, so
 * the SVC continuation installs the stack and TPIDRPRW before any C++ that
 * calls cpu_index() runs.
 */

.syntax unified
.arm
.fpu vfpv3-d16
.section .text, "ax"
.align 2
.global astia_armv7_secondary_entry
.type astia_armv7_secondary_entry, %function
astia_armv7_secondary_entry:
    mov r4, r0                     /* context pointer */

    mrs r1, cpsr
    and r1, r1, #0x1f
    cmp r1, #0x1a                   /* HYP mode? */
    bne 1f

    mrc p15, 4, r1, c14, c1, 0       /* CNTHCTL */
    orr r1, r1, #3                  /* EL1PCTEN | EL1PCEN */
    mcr p15, 4, r1, c14, c1, 0
    isb

    ldr r2, [r4]                   /* SVC stack top */
    ldr r3, [r4, #4]               /* logical CPU index */

    mov r0, #0x1d3                 /* SVC mode, A/I/F masked */
    msr spsr_cxsf, r0
    adr r0, 2f
    .inst 0xe12ef300               /* msr ELR_hyp, r0 */
    .inst 0xe160006e               /* eret */

1:
    /* Started directly in SVC (EL2 not provided). */
    ldr r2, [r4]
    ldr r3, [r4, #4]

2:
    cpsid i
    mov sp, r2                     /* per-CPU SVC stack */
    mcr p15, 0, r3, c13, c0, 4      /* TPIDRPRW */

    /* Per-core VFP/NEON enable, the same setup as the primary in start.S:
       CPACR is banked per core, so a secondary that skips this traps on the
       first context switch. */
    mrc p15, 0, r1, c1, c0, 2       /* CPACR */
    orr r1, r1, #0x00f00000         /* CP10/CP11 full access */
    mcr p15, 0, r1, c1, c0, 2
    isb
    mov r1, #0x40000000             /* FPEXC.EN */
    vmsr fpexc, r1
    isb

    mov r0, r4
    bl astia_armv7_secondary_main

3:
    wfi
    b 3b
.size astia_armv7_secondary_entry, . - astia_armv7_secondary_entry
