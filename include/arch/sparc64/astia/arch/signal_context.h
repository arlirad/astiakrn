#pragma once

#include <stddef.h>
#include <stdint.h>

/* SPARC V9 signal frame for the sun4u port: the return image (mode, out
 * registers, resume point), the callee-saved window registers, the blocked
 * mask and the faulting instruction.  Words 0..27 mirror arch::syscall_return
 * byte for byte (mode, o0-o5, tpc, tnpc, tstate, sp, o7, l0-l7, i6, i7,
 * i0-i5); signal.cpp asserts the kernel mirror and this header agree. */
typedef struct astia_sparc64_signal_context {
    uint64_t mode;
    uint64_t o0, o1, o2, o3, o4, o5;
    uint64_t tpc, tnpc, tstate;
    uint64_t sp;
    uint64_t o7;
    uint64_t l0, l1, l2, l3, l4, l5, l6, l7;
    uint64_t i6, i7;
    uint64_t i0, i1, i2, i3, i4, i5;
    uint64_t blocked;
    uint64_t flags;
    uint64_t fault_tpc;
} astia_sparc64_signal_context_t;

/* ABI pins (astiakrn#868): the signal entry and the sigreturn path consume
 * this frame by offset.  Never reorder or resize a field without updating
 * that assembly.  (The C sources build as C89, so a negative-size array is
 * the assert.) */
#define ASTIA_SPARC64_SIGNAL_ABI(field, offset)   \
    typedef char astia_sparc64_signal_abi_##field \
        [(offsetof(astia_sparc64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_SPARC64_SIGNAL_ABI(mode, 0x00);
ASTIA_SPARC64_SIGNAL_ABI(o0, 0x08);
ASTIA_SPARC64_SIGNAL_ABI(o1, 0x10);
ASTIA_SPARC64_SIGNAL_ABI(o2, 0x18);
ASTIA_SPARC64_SIGNAL_ABI(o3, 0x20);
ASTIA_SPARC64_SIGNAL_ABI(o4, 0x28);
ASTIA_SPARC64_SIGNAL_ABI(o5, 0x30);
ASTIA_SPARC64_SIGNAL_ABI(tpc, 0x38);
ASTIA_SPARC64_SIGNAL_ABI(tnpc, 0x40);
ASTIA_SPARC64_SIGNAL_ABI(tstate, 0x48);
ASTIA_SPARC64_SIGNAL_ABI(sp, 0x50);
ASTIA_SPARC64_SIGNAL_ABI(o7, 0x58);
ASTIA_SPARC64_SIGNAL_ABI(l0, 0x60);
ASTIA_SPARC64_SIGNAL_ABI(l1, 0x68);
ASTIA_SPARC64_SIGNAL_ABI(l2, 0x70);
ASTIA_SPARC64_SIGNAL_ABI(l3, 0x78);
ASTIA_SPARC64_SIGNAL_ABI(l4, 0x80);
ASTIA_SPARC64_SIGNAL_ABI(l5, 0x88);
ASTIA_SPARC64_SIGNAL_ABI(l6, 0x90);
ASTIA_SPARC64_SIGNAL_ABI(l7, 0x98);
ASTIA_SPARC64_SIGNAL_ABI(i6, 0xa0);
ASTIA_SPARC64_SIGNAL_ABI(i7, 0xa8);
ASTIA_SPARC64_SIGNAL_ABI(i0, 0xb0);
ASTIA_SPARC64_SIGNAL_ABI(i1, 0xb8);
ASTIA_SPARC64_SIGNAL_ABI(i2, 0xc0);
ASTIA_SPARC64_SIGNAL_ABI(i3, 0xc8);
ASTIA_SPARC64_SIGNAL_ABI(i4, 0xd0);
ASTIA_SPARC64_SIGNAL_ABI(i5, 0xd8);
ASTIA_SPARC64_SIGNAL_ABI(blocked, 0xe0);
ASTIA_SPARC64_SIGNAL_ABI(flags, 0xe8);
ASTIA_SPARC64_SIGNAL_ABI(fault_tpc, 0xf0);

typedef char
    astia_sparc64_signal_abi_size[(sizeof(astia_sparc64_signal_context_t) == 0xf8) ? 1
                                                                                   : -1];

/* Versioned floating-point extension.
 *
 * The base context above is a frozen ABI consumed by offset, so the FP file
 * rides in a tail appended after it.  `version` is the validity word: a
 * context written before the extension existed has zero there, and sigreturn
 * then leaves the live FP file alone.  The registers are 64-bit doubles on
 * SPARC V9 (%f0-%f62, even numbers), stored one doubleword each. */
#define ASTIA_SPARC64_SIGNAL_FP_VERSION 1u

typedef struct astia_sparc64_signal_fp {
    uint64_t regs[32]; /* %f0-%f62, one doubleword each. */
    uint64_t fsr;      /* Floating-point state register (V9, 64-bit). */
    uint32_t fprs;     /* Floating-point register state. */
    uint32_t version;  /* ASTIA_SPARC64_SIGNAL_FP_VERSION when the file is live. */
    uint32_t reserved; /* Keeps the extension 8-byte sized. */
} astia_sparc64_signal_fp_t;

/* The complete context a current kernel hands to a handler and reads back on
 * sigreturn. */
typedef struct astia_sparc64_signal_context_v2 {
    astia_sparc64_signal_context_t base;
    astia_sparc64_signal_fp_t      fp;
} astia_sparc64_signal_context_v2_t;

#define ASTIA_SPARC64_SIGNAL_FP_ABI(field, offset)   \
    typedef char astia_sparc64_signal_fp_abi_##field \
        [(offsetof(astia_sparc64_signal_fp_t, field) == (offset)) ? 1 : -1]

ASTIA_SPARC64_SIGNAL_FP_ABI(regs, 0x00);
ASTIA_SPARC64_SIGNAL_FP_ABI(fsr, 0x100);
ASTIA_SPARC64_SIGNAL_FP_ABI(fprs, 0x108);
ASTIA_SPARC64_SIGNAL_FP_ABI(version, 0x10c);
ASTIA_SPARC64_SIGNAL_FP_ABI(reserved, 0x110);

#undef ASTIA_SPARC64_SIGNAL_FP_ABI

typedef char astia_sparc64_signal_fp_abi_size[(sizeof(astia_sparc64_signal_fp_t) == 0x118)
                                                  ? 1
                                                  : -1];
typedef char astia_sparc64_signal_v2_abi_size
    [(sizeof(astia_sparc64_signal_context_v2_t) == 0x210) ? 1 : -1];
typedef char astia_sparc64_signal_v2_fp_offset
    [(offsetof(astia_sparc64_signal_context_v2_t, fp) == 0xf8) ? 1 : -1];

/* Install the saved FP file from a signal context.  Called from
 * restore_signal() with the full context storage. */
#ifdef __cplusplus
extern "C" {
#endif
void astia_sparc64_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif
