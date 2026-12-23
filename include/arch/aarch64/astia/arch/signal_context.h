#pragma once

#include <stddef.h>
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

/* ABI pins (astiakrn#868): words 0..21 are the kernel's syscall_return
 * layout (src/arch/aarch64/.../syscall_image.hpp), word 22 starts the signal
 * bookkeeping and the FPSIMD image follows it.  The handler entry and
 * sigreturn consume this frame by offset, so a reorder must fail the build.
 * The C sources may build as C89, where a negative-size array is the assert. */
#define ASTIA_AARCH64_SIGNAL_ABI(field, offset)   \
    typedef char astia_aarch64_signal_abi_##field \
        [(offsetof(astia_aarch64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_AARCH64_SIGNAL_ABI(mode, 0);
ASTIA_AARCH64_SIGNAL_ABI(x0, 8);
ASTIA_AARCH64_SIGNAL_ABI(x5, 48);
ASTIA_AARCH64_SIGNAL_ABI(elr, 56);
ASTIA_AARCH64_SIGNAL_ABI(spsr, 64);
ASTIA_AARCH64_SIGNAL_ABI(sp, 72);
ASTIA_AARCH64_SIGNAL_ABI(x19, 80);
ASTIA_AARCH64_SIGNAL_ABI(x28, 152);
ASTIA_AARCH64_SIGNAL_ABI(x29, 160);
ASTIA_AARCH64_SIGNAL_ABI(x30, 168);
ASTIA_AARCH64_SIGNAL_ABI(tpidr, 176);
ASTIA_AARCH64_SIGNAL_ABI(blocked, 184);
ASTIA_AARCH64_SIGNAL_ABI(flags, 192);
ASTIA_AARCH64_SIGNAL_ABI(fault_elr, 200);
ASTIA_AARCH64_SIGNAL_ABI(fpsr, 208);
ASTIA_AARCH64_SIGNAL_ABI(fpcr, 216);
ASTIA_AARCH64_SIGNAL_ABI(q, 224);

typedef char astia_aarch64_signal_abi_size[(sizeof(astia_aarch64_signal_context_t) == 736)
                                               ? 1
                                               : -1];

#undef ASTIA_AARCH64_SIGNAL_ABI
