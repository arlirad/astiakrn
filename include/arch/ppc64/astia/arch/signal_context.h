#pragma once

#include <stdint.h>

/* Register image the ppc64 fault path hands to the signal machinery. */
typedef struct astia_ppc64_signal_context {
    uint64_t mode;
    uint64_t r3, r4, r5, r6, r7, r8;
    uint64_t srr0, srr1, sp;
    uint64_t r14, r15, r16, r17, r18, r19, r20, r21, r22, r23, r24, r25, r26, r27, r28,
        r29, r30, r31;
    uint64_t lr;
    uint64_t r2;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_srr0;
} astia_ppc64_signal_context_t;
