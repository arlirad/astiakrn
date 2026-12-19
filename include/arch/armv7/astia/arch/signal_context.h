#pragma once

#include <stddef.h>
#include <stdint.h>

/* ARMv7-A return image of a syscall caller.
 *
 * The SVC stub saves r0-r12, the return address and the interrupted CPSR;
 * r13/r14 are banked and restored by RFEIA.  The image keeps the caller-saved
 * argument window (r0-r6, the return value lives in r0), the resume point
 * (pc/cpsr) and the user stack pointer, plus the callee-saved registers the
 * kernel must preserve across the call.
 *
 * The kernel's syscall_return class static_asserts its offsets against this
 * layout. */
typedef struct astia_armv7_syscall_image {
    uint32_t mode;
    uint32_t r[7];      /* r0-r6: return value and syscall arguments */
    uint32_t pc;        /* resume address */
    uint32_t cpsr;      /* resume status */
    uint32_t sp;        /* user stack pointer */
    uint32_t callee[7]; /* r4-r10 */
    uint32_t fp;        /* r11 */
    uint32_t lr;        /* r14 */
} astia_armv7_syscall_image_t;

/* Restorer contract (AAPCS):
 *
 *   handler entry:  sp = context - 8, [sp] = restorer, [sp + 8] = context
 *                   r0 = signo, r1 = info (0 unless ASTIA_SA_SIGINFO),
 *                   r2 = context
 *   restorer entry: the handler returns through LR with sp unchanged, so
 *                   the context is still at [sp + 8].
 *
 * r2 is caller-saved: a handler (and the libc dispatch in front of it) is
 * free to clobber it, so a restorer must locate the context from sp.  The
 * kernel also accepts the slot as a fallback when the context argument
 * handed to SYS_SIGRETURN is unusable. */
#define ASTIA_SIGNAL_CONTEXT_STACK_OFFSET 8

/* Hardware floating-point state of the interrupted thread.
 *
 * context.S saves FPSCR followed by d0-d31 as 32-bit halves in
 * little-endian order (dN = { d[2N], d[2N + 1] }), which needs only 4-byte
 * alignment - all VLDM/VSTM require.  The area is appended after the
 * bookkeeping so every offset above stays stable; a handler may rewrite it
 * and sigreturn installs whatever comes back. */
typedef struct astia_armv7_vfp_state {
    uint32_t fpscr;
    uint32_t d[64];
} astia_armv7_vfp_state_t;

/* The signal bookkeeping the fault path adds on top of the return image. */
typedef struct astia_armv7_signal_context {
    astia_armv7_syscall_image_t image;
    uint32_t                    blocked;
    uint32_t                    flags; /* bit 0: alt stack, bit 1: fault */
    /* Resume PC of a fault image.  sigreturn refuses (default SIGSEGV) a
     * fault image that still resumes here: a handler retries the faulting
     * instruction by clearing the fault flag after repairing the mapping,
     * or skips it by rewriting image.pc. */
    uint32_t                fault_pc;
    astia_armv7_vfp_state_t vfp;
} astia_armv7_signal_context_t;

/* ABI pins.  The trap-entry asm and the sigreturn path address these fields
 * by literal offset, and two drifts have already bitten us: the restorer
 * context offset (ASTIA_SIGNAL_CONTEXT_STACK_OFFSET, which libc once read
 * from the clobbered r2 instead of sp+8) and the cmsghdr wire layout (a
 * 32-bit cmsg_len against a 64-bit kernel ABI).  Pin every field the asm or
 * the kernel's syscall_return touches so a reorder fails the build.
 * The kernel's syscall_return class asserts its own view of the image; these
 * pins are the C-header side of the same contract. */
#if defined(__cplusplus)
#define ASTIA_ARMv7_ABI_PIN(condition) static_assert(condition, #condition)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define ASTIA_ARMv7_ABI_PIN(condition) _Static_assert(condition, #condition)
#else
#define ASTIA_ARMv7_ABI_PIN(condition)
#endif

ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, mode) == 0);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, r) == 4);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, pc) == 32);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, cpsr) == 36);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, sp) == 40);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, callee) == 44);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, fp) == 72);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_syscall_image_t, lr) == 76);
ASTIA_ARMv7_ABI_PIN(sizeof(astia_armv7_syscall_image_t) == 80);

ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, image) == 0);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, blocked) == 80);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, flags) == 84);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, fault_pc) == 88);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, vfp) == 92);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, vfp.fpscr) == 92);
ASTIA_ARMv7_ABI_PIN(offsetof(astia_armv7_signal_context_t, vfp.d) == 96);
ASTIA_ARMv7_ABI_PIN(sizeof(astia_armv7_vfp_state_t) == 260);
ASTIA_ARMv7_ABI_PIN(sizeof(astia_armv7_signal_context_t) == 352);

ASTIA_ARMv7_ABI_PIN(ASTIA_SIGNAL_CONTEXT_STACK_OFFSET == 8);

#undef ASTIA_ARMv7_ABI_PIN
