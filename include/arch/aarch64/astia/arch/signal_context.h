#pragma once

#include <stdint.h>

/* Matches the kernel's 22-word syscall_return prefix, followed by the
 * signal bookkeeping the AArch64 fault path adds. */
typedef struct astia_aarch64_signal_context {
    uint64_t mode;
    uint64_t x0, x1, x2, x3, x4, x5;
    uint64_t elr, spsr, sp;
    uint64_t x19, x20, x21, x22, x23, x24, x25, x26, x27, x28;
    uint64_t x29, x30;
    uint64_t tpidr;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_elr;
} astia_aarch64_signal_context_t;
