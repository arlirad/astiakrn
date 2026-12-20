#pragma once

#include <stddef.h>
#include <stdint.h>

/* Saved user context for the RISC-V signal path. The first 25 words mirror
 * arch::user_context's integer image, followed by FP state and bookkeeping. */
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
    uint64_t t[7];
    uint64_t f[32];
    uint64_t fcsr;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_sepc;
} astia_riscv64_signal_context_t;

#if defined(__cplusplus)
#define ASTIA_RISCV64_SIGNAL_ASSERT(condition, message) static_assert(condition, message)
#else
#define ASTIA_RISCV64_SIGNAL_ASSERT(condition, message) _Static_assert(condition, message)
#endif

ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, mode) == 0,
                            "signal mode ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, a) == 8,
                            "signal a0-a5 ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, sepc) == 56,
                            "signal sepc ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, sstatus) == 64,
                            "signal sstatus ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, sp) == 72,
                            "signal sp ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, callee) == 80,
                            "signal s0-s11 ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, ra) == 176,
                            "signal ra ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, tp) == 184,
                            "signal tp ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, gp) == 192,
                            "signal gp ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, t) == 200,
                            "signal t0-t6 ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, f) == 256,
                            "signal FP register ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, fcsr) == 512,
                            "signal fcsr ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, blocked) == 520,
                            "signal blocked ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, flags) == 528,
                            "signal flags ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, fault_sepc) == 536,
                            "signal fault_sepc ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(sizeof(astia_riscv64_signal_context_t) == 544,
                            "signal context ABI size");

#undef ASTIA_RISCV64_SIGNAL_ASSERT
