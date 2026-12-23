#pragma once

#include <stdint.h>

/* Matches the kernel's 22-word syscall_return prefix, followed by the
 * signal bookkeeping the AArch64 fault path adds and the FPSIMD image the
 * handler is allowed to clobber.
 *
 * The FPSIMD block is 16-byte aligned (the delivery stack places the whole
 * context on a 16-byte boundary): fpsr at 0xd0, fpcr at 0xd8 and q0-q31
 * (two doublewords each) from 0xe0.  The kernel entry/return assembly
 * consumes those offsets, so they are part of the ABI. */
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
    uint64_t fpsr;
    uint64_t fpcr;
    uint64_t q[32][2];
} astia_aarch64_signal_context_t;

#ifdef __cplusplus
extern "C" {
#endif
/* Restore the FPSIMD image of a validated signal context (kernel side,
 * src/arch/aarch64/context.S).  Runs in the sigreturn path just before the
 * return to EL0, replacing the whole FP file. */
void astia_aarch64_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif
