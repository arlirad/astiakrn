#pragma once

#include <stdint.h>

/* Saved user context for the RISC-V signal path.  The arch signal/syscall
 * implementation owns the exact layout; the generic code only round-trips it
 * through the arch functions. */
typedef struct astia_riscv64_signal_context {
    uint64_t mode;
    uint64_t a0, a1, a2, a3, a4, a5;
    uint64_t sepc, sstatus, sp;
    uint64_t s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
    uint64_t ra;
    uint64_t tp;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_sepc;
} astia_riscv64_signal_context_t;
