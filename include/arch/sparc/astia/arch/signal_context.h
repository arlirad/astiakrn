#pragma once

#include <stdint.h>

/* Matches the kernel's SPARC syscall_return prefix (mode, %o0-%o5, %pc,
 * %npc, %psr, %sp, %l0-%l7, %i0-%i7, thread pointer), followed by the signal
 * bookkeeping the fault path adds.  All fields are 64-bit slots in the
 * kernel image even though SPARC V8 is ILP32: the generic signal code treats
 * the context as an opaque word image. */
typedef struct astia_sparc_signal_context {
    uint64_t mode;
    uint64_t o0, o1, o2, o3, o4, o5;
    uint64_t pc, npc, psr, sp;
    uint64_t o7;
    uint64_t l0, l1, l2, l3, l4, l5, l6, l7;
    uint64_t i0, i1, i2, i3, i4, i5, i6, i7;
    uint64_t tp;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_pc;
} astia_sparc_signal_context_t;

/* The restorer ABI reserves one pointer-width slot below the saved context
 * for the restorer address (ASTIA_SIGNAL_FRAME_RESERVE, 8 on ILP32): the
 * handler returns to the restorer with %sp at that slot, so the context
 * starts 8 bytes above the restorer's stack pointer.  The trampoline
 * forwards %sp, which is exactly that slot. */
#define ASTIA_SIGNAL_CONTEXT_STACK_OFFSET 8
