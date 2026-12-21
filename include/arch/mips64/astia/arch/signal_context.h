#pragma once

#include <stdint.h>

/* Signal context saved across a handler on MIPS64: the n64 syscall return
 * image (first 25 words, see syscall_image.hpp) followed by the bookkeeping
 * sigreturn validates.  Pure C so <astia/api/signal.h> can include it from a
 * C translation unit. */
typedef struct astia_mips64_signal_context {
    uint64_t mode;
    uint64_t v0, v1;
    uint64_t a0, a1, a2, a3;
    uint64_t arg4, arg5;
    uint64_t epc;
    uint64_t status;
    uint64_t sp;
    uint64_t callee[8];
    uint64_t fp;
    uint64_t ra;
    uint64_t hi;
    uint64_t lo;
    uint64_t userlocal;
    uint64_t t9; /* PIC call anchor of the interrupted code */
    uint64_t blocked;
    uint64_t flags; /* bit 0: alt stack, bit 1: fault */
    uint64_t fault_epc;
    /* CP1 register file: the hard-float state the handler must see
     * restored on sigreturn (32 n64 FPRs + FCSR). */
    uint64_t f[32];
    uint64_t fcsr;
} astia_mips64_signal_context_t;

/* Restore the CP1 register file from a saved signal context.  Called from
 * restore_signal() with the full context storage. */
#ifdef __cplusplus
extern "C" {
#endif
void astia_mips64_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif
