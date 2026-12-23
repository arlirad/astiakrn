#pragma once

#include <stddef.h>
#include <stdint.h>

/* Matches the ppc kernel's syscall_return layout (mode, r3..r8, SRR0/SRR1,
 * r1, r14..r31, LR, CR, r13, then r0, r2, r9..r12, XER, CTR), followed by the
 * signal bookkeeping the ppc fault path adds.  restore_signal copies the
 * whole syscall_return layout, so every image word must stay contiguous in
 * front of `blocked`.
 *
 * Word map (39-word image, then bookkeeping):
 *   0 mode     1..6 r3..r8   7 SRR0    8 SRR1    9 r1     10..27 r14..r31
 *   28 LR      29 CR        30 r13     31 r0      32 r2    33..36 r9..r12
 *   37 XER     38 CTR       39 blocked 40 flags   41 fault_srr0
 *
 * Word 30 is the thread pointer and word 39 the blocked-signal mask: a66e880b
 * fixed a sigreturn that restored the mask into r13 after tp was appended.
 * b2e38d7a grew the image from 31 to 39 words when r0, r2, r9..r12, XER and
 * CTR became resumable, so the size is ABI too.  The numeric pins live in
 * src/arch/ppc/generic_support.cpp (this header stays plain C).
 *
 * The fault image leaves the r14..r31 words zero: the exception vector only
 * saves the volatile set and a fault context is deliberately non-resumable
 * (sigreturn on it terminates with SIGSEGV).  A syscall-exit image is
 * complete and can be resumed. */
typedef struct astia_ppc_signal_context {
    uint32_t mode;
    uint32_t gpr[6];
    uint32_t srr0;
    uint32_t srr1;
    uint32_t sp;
    uint32_t callee[18];
    uint32_t lr;
    uint32_t cr;
    uint32_t tp;
    uint32_t r0;
    uint32_t r2;
    uint32_t r9;
    uint32_t r10;
    uint32_t r11;
    uint32_t r12;
    uint32_t xer;
    uint32_t ctr;
    uint32_t blocked;
    uint32_t flags;
    uint32_t fault_srr0;
} astia_ppc_signal_context_t;

/* Versioned floating-point extension.
 *
 * The base context above is the frozen 39-word image plus its bookkeeping, so
 * the FPR file rides in a tail appended after it.  `version` is the validity
 * word: zero means an image captured without a live FPR file (an old kernel,
 * or any image on a CPU without the classic FPR facility), and sigreturn then
 * leaves the live FP file alone.  A non-zero version must be exactly
 * ASTIA_PPC_SIGNAL_FP_VERSION; anything else makes sigreturn reject the whole
 * image instead of silently dropping state it does not understand.
 *
 * fpr[] is moved as doublewords (stfd/lfd), so it starts 8-byte aligned: the
 * base is 168 bytes and the extension keeps that alignment.
 *
 * QEMU's ppce500 e500v2 CPU model does not implement the classic FPR facility
 * (PPC_FLOAT omitted): any executed stfd/lfd/mffs/mtfsf faults with HV_EMU,
 * even in supervisor mode and with MSR[FP] set.  Capture and restore are
 * therefore guarded by MSR[FP] in the saved image, which this port keeps out
 * of the user allowlist - the guarded path is inert on e500v2 and written for
 * FPR-capable e500 cores (e500mc, real hardware).
 */
#define ASTIA_PPC_SIGNAL_FP_VERSION 1u

typedef struct astia_ppc_signal_fp {
    uint64_t fpr[32]; /* f0..f31, one doubleword each. */
    /* mffs puts FPSCR in the low half of the doubleword and stfd is
     * big-endian, so the FPSCR lands 4 bytes after the store: 0x100 holds
     * the version tag (the store's undefined high word) and 0x104 holds
     * FPSCR.  A restore reads the version first, then lfd 0x100 + mtfsf
     * consumes the FPSCR half. */
    uint32_t version; /* ASTIA_PPC_SIGNAL_FP_VERSION when the file is live. */
    uint32_t fpscr;   /* Floating-point status and control register. */
} astia_ppc_signal_fp_t;

/* The complete context a current kernel hands to a handler and reads back on
 * sigreturn. */
typedef struct astia_ppc_signal_context_v2 {
    astia_ppc_signal_context_t base;
    astia_ppc_signal_fp_t      fp;
} astia_ppc_signal_context_v2_t;

/* Capture/install the FP tail.  `srr1` is the saved image MSR: neither helper
 * executes an FP instruction unless MSR[FP] is set in it, and restore also
 * requires the current version word. */
#ifdef __cplusplus
extern "C" {
#endif
void astia_ppc_capture_signal_fp(astia_ppc_signal_fp_t* fp, uint32_t srr1);
void astia_ppc_restore_signal_fp(const astia_ppc_signal_fp_t* fp, uint32_t srr1);
#ifdef __cplusplus
}
#endif

/* ABI pins (astiakrn#868): words 0..38 of the base context are the kernel's
 * syscall_return layout (src/arch/ppc/.../syscall_image.hpp pins every word
 * on its side); blocked starts the signal bookkeeping.  The FP tail is a
 * separate type appended after it.  The C sources may build as C89, where a
 * negative-size array is the assert. */
#define ASTIA_PPC_SIGNAL_ABI(field, offset)   \
    typedef char astia_ppc_signal_abi_##field \
        [(offsetof(astia_ppc_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_PPC_SIGNAL_ABI(mode, 0);
ASTIA_PPC_SIGNAL_ABI(gpr, 4);
ASTIA_PPC_SIGNAL_ABI(srr0, 28);
ASTIA_PPC_SIGNAL_ABI(srr1, 32);
ASTIA_PPC_SIGNAL_ABI(sp, 36);
ASTIA_PPC_SIGNAL_ABI(callee, 40);
ASTIA_PPC_SIGNAL_ABI(lr, 112);
ASTIA_PPC_SIGNAL_ABI(cr, 116);
ASTIA_PPC_SIGNAL_ABI(tp, 120);
ASTIA_PPC_SIGNAL_ABI(r0, 124);
ASTIA_PPC_SIGNAL_ABI(r2, 128);
ASTIA_PPC_SIGNAL_ABI(r9, 132);
ASTIA_PPC_SIGNAL_ABI(r10, 136);
ASTIA_PPC_SIGNAL_ABI(r11, 140);
ASTIA_PPC_SIGNAL_ABI(r12, 144);
ASTIA_PPC_SIGNAL_ABI(xer, 148);
ASTIA_PPC_SIGNAL_ABI(ctr, 152);
ASTIA_PPC_SIGNAL_ABI(blocked, 156);
ASTIA_PPC_SIGNAL_ABI(flags, 160);
ASTIA_PPC_SIGNAL_ABI(fault_srr0, 164);

typedef char
    astia_ppc_signal_abi_size[(sizeof(astia_ppc_signal_context_t) == 168) ? 1 : -1];

#undef ASTIA_PPC_SIGNAL_ABI
