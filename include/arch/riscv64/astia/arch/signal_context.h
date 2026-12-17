#pragma once

#include <stdint.h>

/* Saved user context for the RISC-V signal path.  The first 25 words mirror
 * arch::user_context's user_image (mode, a0-a5, sepc, sstatus, sp, s0-s11,
 * ra, tp, gp); the tail carries the signal bookkeeping. */
typedef struct astia_riscv64_signal_context {
    uint64_t mode;
    uint64_t a[6];
    uint64_t sepc;
    uint64_t sstatus;
    uint64_t sp;
    uint64_t callee[12];
    uint64_t ra;
    uint64_t tp;
    uint64_t gp;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_sepc;
} astia_riscv64_signal_context_t;
