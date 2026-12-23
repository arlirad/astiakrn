#pragma once

#include <stddef.h>
#include <stdint.h>

/* Register image the ppc64 fault path hands to the signal machinery. */
typedef struct astia_ppc64_signal_context {
    uint64_t mode;
    uint64_t r3, r4, r5, r6, r7, r8;
    uint64_t srr0, srr1, sp;
    uint64_t r14, r15, r16, r17, r18, r19, r20, r21, r22, r23, r24, r25, r26, r27, r28,
        r29, r30, r31;
    uint64_t lr;
    uint64_t r2;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_srr0;
} astia_ppc64_signal_context_t;

/* ABI pins (astiakrn#868): words 0..29 mirror the kernel's syscall_return
 * layout (src/arch/ppc64/.../syscall_image.hpp: mode, r3-r8, srr0, srr1, sp,
 * callee r14-r31, lr, r2); blocked starts the signal bookkeeping.  The
 * handler entry and sigreturn address the frame by offset, so a reorder must
 * fail the build.  The C sources may build as C89, where a negative-size
 * array is the assert. */
#define ASTIA_PPC64_SIGNAL_ABI(field, offset)   \
    typedef char astia_ppc64_signal_abi_##field \
        [(offsetof(astia_ppc64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_PPC64_SIGNAL_ABI(mode, 0);
ASTIA_PPC64_SIGNAL_ABI(r3, 8);
ASTIA_PPC64_SIGNAL_ABI(r8, 48);
ASTIA_PPC64_SIGNAL_ABI(srr0, 56);
ASTIA_PPC64_SIGNAL_ABI(srr1, 64);
ASTIA_PPC64_SIGNAL_ABI(sp, 72);
ASTIA_PPC64_SIGNAL_ABI(r14, 80);
ASTIA_PPC64_SIGNAL_ABI(r31, 216);
ASTIA_PPC64_SIGNAL_ABI(lr, 224);
ASTIA_PPC64_SIGNAL_ABI(r2, 232);
ASTIA_PPC64_SIGNAL_ABI(blocked, 240);
ASTIA_PPC64_SIGNAL_ABI(flags, 248);
ASTIA_PPC64_SIGNAL_ABI(fault_srr0, 256);

typedef char
    astia_ppc64_signal_abi_size[(sizeof(astia_ppc64_signal_context_t) == 264) ? 1 : -1];

#undef ASTIA_PPC64_SIGNAL_ABI
