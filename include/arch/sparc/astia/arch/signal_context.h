#pragma once

#include <stddef.h>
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

/* Offset pins against the kernel's syscall_return prefix and sigreturn
 * write-back.  The prefix has drifted before (a missing %o7 slot made the
 * kernel mirror and this header disagree while both stayed self-consistent),
 * so every slot the assembly or the generic signal code touches is pinned. */
#if defined(__cplusplus)
#define ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(field, offset)                     \
    static_assert(offsetof(astia_sparc_signal_context_t, field) == (offset), \
                  "astia_sparc_signal_context_t: " #field " moved")
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(field, offset)                      \
    _Static_assert(offsetof(astia_sparc_signal_context_t, field) == (offset), \
                   "astia_sparc_signal_context_t: " #field " moved")
#else
#define ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(field, offset)
#endif

ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(mode, 0);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o0, 8);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o1, 16);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o2, 24);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o3, 32);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o4, 40);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o5, 48);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(pc, 56);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(npc, 64);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(psr, 72);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(sp, 80);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(o7, 88);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l0, 96);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l1, 104);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l2, 112);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l3, 120);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l4, 128);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l5, 136);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l6, 144);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(l7, 152);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i0, 160);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i1, 168);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i2, 176);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i3, 184);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i4, 192);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i5, 200);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i6, 208);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(i7, 216);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(tp, 224);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(blocked, 232);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(flags, 240);
ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT(fault_pc, 248);
#if defined(__cplusplus)
static_assert(sizeof(astia_sparc_signal_context_t) == 256,
              "astia_sparc_signal_context_t: size changed");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(astia_sparc_signal_context_t) == 256,
               "astia_sparc_signal_context_t: size changed");
#endif

#undef ASTIA_SPARC_SIGNAL_CONTEXT_ASSERT

/* Versioned floating-point extension.
 *
 * The base context above is a frozen 256-byte ABI, so the floating-point
 * file rides in a tail appended after it.  `version` is the validity word:
 * a context written before the extension existed has zero there, and
 * sigreturn then leaves the live FP file alone.  %f0-%f31 are 32-bit
 * registers but are only ever moved as sixteen doubleword pairs (std/ldd),
 * so regs[] must stay at an 8-byte-aligned offset from the context base. */
#define ASTIA_SPARC_SIGNAL_FP_VERSION 1u

typedef struct astia_sparc_signal_fp {
    uint32_t regs[32]; /* %f0-%f31, one word each. */
    uint32_t fsr;      /* Floating-point state register. */
    uint32_t fprs;     /* Floating-point register state. */
    uint32_t version;  /* ASTIA_SPARC_SIGNAL_FP_VERSION when the file is live. */
    uint32_t reserved; /* Keeps the extension 8-byte sized. */
} astia_sparc_signal_fp_t;

/* The complete context a current kernel hands to a handler and reads back
 * on sigreturn. */
typedef struct astia_sparc_signal_context_v2 {
    astia_sparc_signal_context_t base;
    astia_sparc_signal_fp_t      fp;
} astia_sparc_signal_context_v2_t;

#if defined(__cplusplus)
static_assert(sizeof(astia_sparc_signal_fp_t) == 144,
              "astia_sparc_signal_fp_t: size changed");
static_assert(offsetof(astia_sparc_signal_context_v2_t, fp) == 256,
              "astia_sparc_signal_context_v2_t: fp moved");
static_assert(sizeof(astia_sparc_signal_context_v2_t) == 400,
              "astia_sparc_signal_context_v2_t: size changed");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(astia_sparc_signal_fp_t) == 144,
               "astia_sparc_signal_fp_t: size changed");
_Static_assert(offsetof(astia_sparc_signal_context_v2_t, fp) == 256,
               "astia_sparc_signal_context_v2_t: fp moved");
_Static_assert(sizeof(astia_sparc_signal_context_v2_t) == 400,
               "astia_sparc_signal_context_v2_t: size changed");
#endif

/* Install the saved FP file from a signal context.  Called from
 * restore_signal() with the full context storage. */
#ifdef __cplusplus
extern "C" {
#endif
void astia_sparc_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif

/* The restorer ABI reserves one pointer-width slot below the saved context
 * for the restorer address (ASTIA_SIGNAL_FRAME_RESERVE, 8 on ILP32): the
 * handler returns to the restorer with %sp at that slot, so the context
 * starts 8 bytes above the restorer's stack pointer.  The trampoline
 * forwards %sp, which is exactly that slot. */
#define ASTIA_SIGNAL_CONTEXT_STACK_OFFSET 8
