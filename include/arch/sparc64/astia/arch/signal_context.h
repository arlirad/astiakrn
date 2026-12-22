#pragma once

#include <stddef.h>
#include <stdint.h>

/* SPARC V9 signal frame for the sun4u port: the return image (mode, out
 * registers, resume point), the callee-saved window registers, the blocked
 * mask and the faulting instruction.  Mirrors arch::syscall_return plus the
 * signal bookkeeping; generic_support.cpp asserts the two agree. */
typedef struct astia_sparc64_signal_context {
    uint64_t mode;
    uint64_t o0, o1, o2, o3, o4, o5, o7;
    uint64_t tpc, tnpc, tstate;
    uint64_t sp;
    uint64_t l0, l1, l2, l3, l4, l5, l6, l7;
    uint64_t i0, i1, i2, i3, i4, i5, i6, i7;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_tpc;
} astia_sparc64_signal_context_t;

/* ABI pins: the signal entry and the sigreturn path consume this frame by
 * offset.  Never reorder or resize a field without updating that assembly.
 * (The C sources build as C89, so a negative-size array is the assert.) */
#define ASTIA_SPARC64_SIGNAL_ABI(field, offset)   \
    typedef char astia_sparc64_signal_abi_##field \
        [(offsetof(astia_sparc64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_SPARC64_SIGNAL_ABI(mode, 0x00);
ASTIA_SPARC64_SIGNAL_ABI(o0, 0x08);
ASTIA_SPARC64_SIGNAL_ABI(o5, 0x30);
ASTIA_SPARC64_SIGNAL_ABI(o7, 0x38);
ASTIA_SPARC64_SIGNAL_ABI(tpc, 0x40);
ASTIA_SPARC64_SIGNAL_ABI(tnpc, 0x48);
ASTIA_SPARC64_SIGNAL_ABI(tstate, 0x50);
ASTIA_SPARC64_SIGNAL_ABI(sp, 0x58);
ASTIA_SPARC64_SIGNAL_ABI(l0, 0x60);
ASTIA_SPARC64_SIGNAL_ABI(i0, 0xa0);
ASTIA_SPARC64_SIGNAL_ABI(i7, 0xd8);
ASTIA_SPARC64_SIGNAL_ABI(blocked, 0xe0);
ASTIA_SPARC64_SIGNAL_ABI(flags, 0xe8);
ASTIA_SPARC64_SIGNAL_ABI(fault_tpc, 0xf0);

typedef char
    astia_sparc64_signal_abi_size[(sizeof(astia_sparc64_signal_context_t) == 0xf8) ? 1
                                                                                   : -1];
