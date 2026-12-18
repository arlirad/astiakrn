/*
 * Synthetic exception-entry probes for the ppc32 bring-up stage.
 *
 * Each probe primes one save/restore pair (CSRR or MCSRR) and enters a vector
 * stub directly, exactly as the matching interrupt class would.  The stub
 * builds its frame, dispatches to the registered C handler, and returns
 * through rfci - or, for machine check, through rfmci when the CPU has it and
 * otherwise through SRR with rfi.  The continuation address installed in the
 * pair returns here, and the probe then returns to C.
 *
 * The interrupted LR is parked in a global: the return from the continuation
 * arrives with LR still holding the post-bctrl address, so the probe cannot
 * recover its own caller from LR.
 */

.section .bss
.p2align 2

/* Enter the vector with MSR[CE] and MSR[DE] set.  A branch into the stub is
 * not an interrupt, so the hardware does not clear them: this is what makes
 * the vector prologue's own masking observable (the C side checks the MSR
 * the handler sees), and the primed pair restores them on return.
 * No critical source is armed and DBCR0[IDM] is clear at the call sites, so
 * neither bit can actually trigger an interrupt here. */
.macro ASTIA_PROBE_OPEN_CE_DE
    mfmsr %r6
    oris %r6, %r6, 0x0002 /* MSR[CE], bit 17 from the LSB */
    ori %r6, %r6, 0x0200  /* MSR[DE], bit 9 from the LSB */
    mtmsr %r6
    isync
.endm


/* Parked by the probes: see above.  Not .text - these are writable state. */
.global astia_ppc_probe_lr
astia_ppc_probe_lr:
    .space 4

/* r1 at the bctrl into the vector: what the frame records as the
 * interrupted stack. */
.global astia_ppc_probe_sp
astia_ppc_probe_sp:
    .space 4

.section .text
.p2align 2

/* void astia_ppc_probe_csrr(void (*vector)(), u32 return_address, u32 msr) */
.global astia_ppc_probe_csrr
.type astia_ppc_probe_csrr, @function
astia_ppc_probe_csrr:
    mflr %r0
    lis %r6, astia_ppc_probe_lr@ha
    stw %r0, astia_ppc_probe_lr@l(%r6)
    lis %r6, astia_ppc_probe_sp@ha
    stw %r1, astia_ppc_probe_sp@l(%r6)
    mtspr 58, %r4 /* CSRR0 */
    mtspr 59, %r5 /* CSRR1 */
    ASTIA_PROBE_OPEN_CE_DE
    mtctr %r3
    bctrl
    lis %r6, astia_ppc_probe_lr@ha
    lwz %r0, astia_ppc_probe_lr@l(%r6)
    mtlr %r0
    blr
.size astia_ppc_probe_csrr, . - astia_ppc_probe_csrr

/* void astia_ppc_probe_mcsrr(void (*vector)(), u32 return_address, u32 msr) */
.global astia_ppc_probe_mcsrr
.type astia_ppc_probe_mcsrr, @function
astia_ppc_probe_mcsrr:
    mflr %r0
    lis %r6, astia_ppc_probe_lr@ha
    stw %r0, astia_ppc_probe_lr@l(%r6)
    lis %r6, astia_ppc_probe_sp@ha
    stw %r1, astia_ppc_probe_sp@l(%r6)
    mtspr 570, %r4 /* MCSRR0 */
    mtspr 571, %r5 /* MCSRR1 */
    ASTIA_PROBE_OPEN_CE_DE
    mtctr %r3
    bctrl
    lis %r6, astia_ppc_probe_lr@ha
    lwz %r0, astia_ppc_probe_lr@l(%r6)
    mtlr %r0
    blr
.size astia_ppc_probe_mcsrr, . - astia_ppc_probe_mcsrr
