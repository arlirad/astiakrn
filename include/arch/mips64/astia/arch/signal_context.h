#pragma once

#include <stddef.h>
#include <stdint.h>

/* Signal context saved across a handler on MIPS64: the n64 syscall return
 * image (first 26 words, see syscall_image.hpp) followed by the bookkeeping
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

/* ABI pins (astiakrn#868): words 0..25 are exactly the kernel's n64
 * syscall_return layout (src/arch/mips64/.../syscall_image.hpp); blocked
 * starts the sigreturn bookkeeping and the CP1 tail follows it.  A field
 * that moves under the signal entry or sigreturn must fail the build.  The
 * C sources may build as C89, where a negative-size array is the assert. */
#define ASTIA_MIPS64_SIGNAL_ABI(field, offset)   \
    typedef char astia_mips64_signal_abi_##field \
        [(offsetof(astia_mips64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_MIPS64_SIGNAL_ABI(mode, 0);
ASTIA_MIPS64_SIGNAL_ABI(v0, 8);
ASTIA_MIPS64_SIGNAL_ABI(a0, 24);
ASTIA_MIPS64_SIGNAL_ABI(arg5, 64);
ASTIA_MIPS64_SIGNAL_ABI(epc, 72);
ASTIA_MIPS64_SIGNAL_ABI(status, 80);
ASTIA_MIPS64_SIGNAL_ABI(sp, 88);
ASTIA_MIPS64_SIGNAL_ABI(callee, 96);
ASTIA_MIPS64_SIGNAL_ABI(fp, 160);
ASTIA_MIPS64_SIGNAL_ABI(ra, 168);
ASTIA_MIPS64_SIGNAL_ABI(hi, 176);
ASTIA_MIPS64_SIGNAL_ABI(lo, 184);
ASTIA_MIPS64_SIGNAL_ABI(userlocal, 192);
ASTIA_MIPS64_SIGNAL_ABI(t9, 200);
ASTIA_MIPS64_SIGNAL_ABI(blocked, 208);
ASTIA_MIPS64_SIGNAL_ABI(flags, 216);
ASTIA_MIPS64_SIGNAL_ABI(fault_epc, 224);
ASTIA_MIPS64_SIGNAL_ABI(f, 232);
ASTIA_MIPS64_SIGNAL_ABI(fcsr, 488);

typedef char
    astia_mips64_signal_abi_size[(sizeof(astia_mips64_signal_context_t) == 496) ? 1 : -1];

#undef ASTIA_MIPS64_SIGNAL_ABI

/* Restore the CP1 register file from a saved signal context.  Called from
 * restore_signal() with the full context storage. */
#ifdef __cplusplus
extern "C" {
#endif
void astia_mips64_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif
