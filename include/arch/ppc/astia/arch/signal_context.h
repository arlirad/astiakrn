#pragma once

#include <stdint.h>

/* Matches the ppc kernel's syscall_return layout (mode, r3..r8, SRR0/SRR1,
 * r1, r14..r31, LR, CR, r13, then r0, r2, r9..r12, XER, CTR), followed by the
 * signal bookkeeping the ppc fault path adds.  restore_signal copies the
 * whole syscall_return layout, so every image word must stay contiguous in
 * front of `blocked`.
 *
 * The fault image leaves the r14..r31 words zero: the exception vector only
 * saves the volatile set and a fault context is deliberately non-resumable
 * (sigreturn on it terminates with SIGSEGV).  A syscall-exit image is
 * complete and can be resumed. */
typedef struct astia_ppc_signal_context {
    uint32_t mode;
    uint32_t gpr[6];
    uint32_t srr0;
    uint32_t srr1;
    uint32_t sp;
    uint32_t callee[18];
    uint32_t lr;
    uint32_t cr;
    uint32_t tp;
    uint32_t r0;
    uint32_t r2;
    uint32_t r9;
    uint32_t r10;
    uint32_t r11;
    uint32_t r12;
    uint32_t xer;
    uint32_t ctr;
    uint32_t blocked;
    uint32_t flags;
    uint32_t fault_srr0;
} astia_ppc_signal_context_t;
