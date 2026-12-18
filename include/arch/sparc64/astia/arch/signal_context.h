#pragma once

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
