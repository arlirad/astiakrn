/*
 * Synthetic exception-entry probes for the ppc32 bring-up stage.
 *
 * Each probe primes one save/restore pair (CSRR or MCSRR) and enters a vector
 * stub directly, exactly as the matching interrupt class would.  The stub
 * builds its frame, dispatches to the registered C handler, and returns
 * through rfci/rfmci; the continuation address installed in the pair returns
 * here, and the probe then returns to C.
 *
 * The interrupted LR is parked in a global: the return from the continuation
 * arrives with LR still holding the post-bctrl address, so the probe cannot
 * recover its own caller from LR.
 */

.section .text
.p2align 2

.global astia_ppc_probe_lr
astia_ppc_probe_lr:
    .long 0

/* r1 at the bctrl into the vector: what the frame records as the
 * interrupted stack. */
.global astia_ppc_probe_sp
astia_ppc_probe_sp:
    .long 0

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
    mtctr %r3
    bctrl
    lis %r6, astia_ppc_probe_lr@ha
    lwz %r0, astia_ppc_probe_lr@l(%r6)
    mtlr %r0
    blr
.size astia_ppc_probe_mcsrr, . - astia_ppc_probe_mcsrr
