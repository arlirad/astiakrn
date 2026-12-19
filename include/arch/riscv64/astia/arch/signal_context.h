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

ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, f) == 200,
                            "signal FP register ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, fcsr) == 456,
                            "signal fcsr ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, blocked) == 464,
                            "signal blocked ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, flags) == 472,
                            "signal flags ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(offsetof(astia_riscv64_signal_context_t, fault_sepc) == 480,
                            "signal fault_sepc ABI offset");
ASTIA_RISCV64_SIGNAL_ASSERT(sizeof(astia_riscv64_signal_context_t) == 488,
                            "signal context ABI size");

#undef ASTIA_RISCV64_SIGNAL_ASSERT
