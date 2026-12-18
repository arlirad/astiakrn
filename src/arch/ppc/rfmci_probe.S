/*
 * rfmci availability probe for the ppc32 port.
 *
 * Book E returns from a machine check with rfmci, and the e500v2 core
 * implements it.  QEMU's e500v2 model does not (PPC_RFMCI is absent from its
 * instruction flags), so the vector restore path falls back to copying the
 * MCSRR image into SRR0/SRR1 and returning with rfi.  The two cases cannot
 * be told apart from the CPU's PVR - QEMU reports the same e500v2 PVR as the
 * hardware - so the choice is probed once at boot by executing rfmci with a
 * controlled MCSRR image:
 *
 *   - if the instruction is implemented, it returns to the continuation
 *     below and ppc_rfmci_probe returns 1;
 *   - if it is not, the CPU raises an illegal-instruction program
 *     exception; the temporary IVOR6 handler in exception.cpp redirects the
 *     return to ppc_rfmci_probe_recovery, which returns 0.
 *
 * The IVOR6 redirection window is a few instructions at boot with interrupts
 * masked (before the scheduler exists), so no unrelated program exception can
 * be misrouted there in practice; the handler is restored immediately.
 *
 * Both endings restore SRR0/SRR1 and MCSRR0/MCSRR1, so the probe leaves no
 * image behind.  ppc_rfmci_available is read by the machine-check restore
 * path in vectors.S; zero (the rfi fallback) is the safe default.
 */

.section .bss
.p2align 2
/* 1 when the CPU implements rfmci; set by detect_rfmci() at boot. */
.global ppc_rfmci_available
ppc_rfmci_available:
    .space 4

/* Saved live state: SRR0, SRR1, MCSRR0, MCSRR1. */
rfmci_probe_state:
    .space 16

.section .text
.p2align 2

/* u32 ppc_rfmci_probe(void): 1 when rfmci executed, 0 when it faulted. */
.global ppc_rfmci_probe
.type ppc_rfmci_probe, @function
ppc_rfmci_probe:
    lis %r6, rfmci_probe_state@ha
    mfsrr0 %r0
    stw %r0, rfmci_probe_state@l+0(%r6)
    mfsrr1 %r0
    stw %r0, rfmci_probe_state@l+4(%r6)
    mfspr %r0, 570 /* MCSRR0 */
    stw %r0, rfmci_probe_state@l+8(%r6)
    mfspr %r0, 571 /* MCSRR1 */
    stw %r0, rfmci_probe_state@l+12(%r6)

    /* A machine-check return to the continuation with the live MSR. */
    mfmsr %r0
    mtspr 571, %r0
    lis %r0, .Lrfmci_continuation@ha
    addi %r0, %r0, .Lrfmci_continuation@l
    mtspr 570, %r0
    rfmci

.Lrfmci_continuation:
    li %r3, 1
    b .Lrfmci_finish

/* Entered by the program-exception handler's rfi when rfmci is illegal.
 * The vector restored LR from its frame, so LR still holds the return
 * address of the call into ppc_rfmci_probe. */
.global ppc_rfmci_probe_recovery
.type ppc_rfmci_probe_recovery, @function
ppc_rfmci_probe_recovery:
    li %r3, 0

.Lrfmci_finish:
    lis %r6, rfmci_probe_state@ha
    lwz %r0, rfmci_probe_state@l+8(%r6)
    mtspr 570, %r0
    lwz %r0, rfmci_probe_state@l+12(%r6)
    mtspr 571, %r0
    lwz %r0, rfmci_probe_state@l+0(%r6)
    mtsrr0 %r0
    lwz %r0, rfmci_probe_state@l+4(%r6)
    mtsrr1 %r0
    blr
.size ppc_rfmci_probe, . - ppc_rfmci_probe
