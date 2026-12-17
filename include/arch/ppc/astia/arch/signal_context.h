#pragma once

#include <stdint.h>

/* Matches the ppc kernel's syscall_return layout (mode, r3..r8, SRR0/SRR1,
 * r1, r14..r31, LR, CR, r13), followed by the signal bookkeeping the ppc
 * fault path adds.  The r13 word must stay in the image prefix: restore_signal
 * copies the whole syscall_return layout and the next word is `blocked`. */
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
    uint32_t blocked;
    uint32_t flags;
    uint32_t fault_srr0;
} astia_ppc_signal_context_t;
