#pragma once

/* The restorer is entered with sp pointing at the slot just below the saved
 * context (the kernel stores the restorer address there), so the context is
 * a fixed 8-byte step above the restorer's stack pointer.  The kernel falls
 * back to that slot when the trampoline's argument register is unusable. */
#define ASTIA_SIGNAL_CONTEXT_STACK_OFFSET 8

#include <stddef.h>
#include <stdint.h>

/* Saved user context for the RISC-V 32-bit signal path.  The arch
 * signal/syscall implementation owns the exact layout; the generic code only
 * round-trips it through the arch functions.  One XLEN per register.
 *
 * Every register a C handler may clobber is saved: ra, a0-a7 and t0-t6
 * (caller-saved), plus the callee-saved s0-s11, sp, tp and gp.  The
 * alternate-stack address is not stored here: generic delivery selects the
 * stack from the process's signal stack and the flags word only records
 * that it was used, for the restore state. */
typedef struct astia_riscv32_signal_context {
    uint32_t mode;
    uint32_t a0, a1, a2, a3, a4, a5, a6, a7;
    uint32_t sepc, sstatus, sp;
    uint32_t s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
    uint32_t ra;
    uint32_t tp;
    uint32_t gp;
    uint32_t t0, t1, t2, t3, t4, t5, t6;
    uint32_t blocked;
    uint32_t flags;
    uint32_t fault_sepc;
} astia_riscv32_signal_context_t;

/* The layout is the kernel <-> libc ABI: the syscall-return prefix ends at
 * `blocked` and the whole context is one fixed size.  Pin both so a field
 * cannot move silently (astiakrn#868). */
#if defined(__cplusplus)
static_assert(sizeof(astia_riscv32_signal_context_t) == 37 * sizeof(uint32_t),
              "signal context ABI");
static_assert(offsetof(astia_riscv32_signal_context_t, blocked) == 34 * sizeof(uint32_t),
              "syscall prefix ABI");
#else
_Static_assert(sizeof(astia_riscv32_signal_context_t) == 37 * sizeof(uint32_t),
               "signal context ABI");
_Static_assert(offsetof(astia_riscv32_signal_context_t, blocked) == 34 * sizeof(uint32_t),
               "syscall prefix ABI");
#endif

#if defined(__cplusplus)
#define ASTIA_RISCV32_SIGNAL_ASSERT(condition, message) static_assert(condition, message)
#else
#define ASTIA_RISCV32_SIGNAL_ASSERT(condition, message) _Static_assert(condition, message)
#endif

ASTIA_RISCV32_SIGNAL_ASSERT(offsetof(astia_riscv32_signal_context_t, t0) == 108,
                            "signal t0-t6 ABI offset");
ASTIA_RISCV32_SIGNAL_ASSERT(offsetof(astia_riscv32_signal_context_t, blocked) == 136,
                            "signal blocked ABI offset");
ASTIA_RISCV32_SIGNAL_ASSERT(offsetof(astia_riscv32_signal_context_t, flags) == 140,
                            "signal flags ABI offset");
ASTIA_RISCV32_SIGNAL_ASSERT(offsetof(astia_riscv32_signal_context_t, fault_sepc) == 144,
                            "signal fault_sepc ABI offset");
ASTIA_RISCV32_SIGNAL_ASSERT(sizeof(astia_riscv32_signal_context_t) == 148,
                            "signal context ABI size");

#undef ASTIA_RISCV32_SIGNAL_ASSERT
