#pragma once

#include <stdint.h>

/* Matches the ppc kernel's 30-word syscall_return prefix (mode, r3..r8,
 * SRR0/SRR1, r1, r14..r31, LR, CR), followed by the signal bookkeeping the
 * ppc fault path adds. */
typedef struct astia_ppc_signal_context {
    uint32_t mode;
    uint32_t gpr[6];
    uint32_t srr0;
    uint32_t srr1;
    uint32_t sp;
    uint32_t callee[18];
    uint32_t lr;
    uint32_t cr;
    uint32_t blocked;
    uint32_t flags;
    uint32_t fault_srr0;
} astia_ppc_signal_context_t;
