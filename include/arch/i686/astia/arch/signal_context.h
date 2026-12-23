#pragma once

#include <stdint.h>

/* The i686 signal frame: general registers, the interrupted eip/esp/eflags,
 * the blocked mask and the faulting instruction.  32-bit pointers keep the
 * whole frame well inside astia::arch::max_signal_context_bytes.
 *
 * Restorer contract (i386 cdecl):
 *
 *   handler entry:  [esp]     restorer
 *                   [esp+4]   signo
 *                   [esp+8]   info    (0 unless ASTIA_SA_SIGINFO)
 *                   [esp+12]  context (always: the restorer needs it)
 *                   [esp+20]  this structure
 *
 * The handler enters at esp % 16 == 12, the i386 SysV state at a function
 * entry (a call pushed the 4-byte return address), so an SSE-using handler
 * never #GPs on a misaligned frame.
 *   restorer entry: esp = handler entry esp + 4 (the handler's `ret` popped
 *                   the restorer address), so the context pointer sits at
 *                   [esp+8] and a restorer can issue
 *                   SYS_SIGRETURN(context) without any other state.
 *
 * ASTIA_SIGNAL_FRAME_RESERVE is the number of bytes the generic delivery
 * reserves below this structure for those four argument slots. */
#define ASTIA_SIGNAL_FRAME_RESERVE 20

/* The layout is the restorer/sigreturn ABI: the pointer the handler finds at
 * [esp+12] names this structure and SYS_SIGRETURN restores the fields below.
 * Pinned so a field cannot move under the contract by accident. */
#if defined(__cplusplus)
#define ASTIA_I686_SIGNAL_ASSERT(condition, message) static_assert(condition, message)
#else
#define ASTIA_I686_SIGNAL_ASSERT(condition, message) _Static_assert(condition, message)
#endif

typedef struct astia_i686_signal_context {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint32_t eip, esp, eflags;
    uint32_t blocked;
    /* Nonzero when the interrupted context was running on the signal
     * alternative stack; sigreturn restores that state. */
    uint32_t alt_stack;
    /* Resume eip of a fault image; 0 for a syscall-exit image.  sigreturn
     * treats a context that still resumes here as an unhandled fault. */
    uint32_t fault_eip;
    /* x87/MMX control state and the eight 80-bit registers (the low 10
     * bytes of each FXSAVE slot), MXCSR and the eight XMM registers: the
     * compact form of the 512-byte FX area. */
    uint16_t fp_control;
    uint16_t fp_status;
    uint16_t fp_tag;
    uint32_t mxcsr;
    uint8_t  fp_st[8][10];
    /* XMM0-7, the SSE register file an i686 user context can address.  A
     * handler may use SSE (the port enables CR4.OSFXSR), so sigreturn has to
     * put these back or the interrupted thread resumes corrupted. */
    uint8_t fp_xmm[8][16];
} astia_i686_signal_context_t;

#ifdef __cplusplus
extern "C" {
#endif
/* Restore the x87/MXCSR image of a validated signal context (kernel side,
 * src/arch/i686/cpu/context.cpp). */
void astia_i686_restore_signal_fp(const void* context);
#ifdef __cplusplus
}
#endif

ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, eax) ==
                             0 * sizeof(uint32_t),
                         "signal context: eax offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, ebx) ==
                             1 * sizeof(uint32_t),
                         "signal context: ebx offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, ecx) ==
                             2 * sizeof(uint32_t),
                         "signal context: ecx offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, edx) ==
                             3 * sizeof(uint32_t),
                         "signal context: edx offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, esi) ==
                             4 * sizeof(uint32_t),
                         "signal context: esi offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, edi) ==
                             5 * sizeof(uint32_t),
                         "signal context: edi offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, ebp) ==
                             6 * sizeof(uint32_t),
                         "signal context: ebp offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, eip) ==
                             7 * sizeof(uint32_t),
                         "signal context: eip offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, esp) ==
                             8 * sizeof(uint32_t),
                         "signal context: esp offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, eflags) ==
                             9 * sizeof(uint32_t),
                         "signal context: eflags offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, blocked) ==
                             10 * sizeof(uint32_t),
                         "signal context: blocked offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, alt_stack) ==
                             11 * sizeof(uint32_t),
                         "signal context: alt_stack offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, fault_eip) ==
                             12 * sizeof(uint32_t),
                         "signal context: fault_eip offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, fp_control) ==
                             52,
                         "signal context: fp_control offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, mxcsr) == 60,
                         "signal context: mxcsr offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, fp_st) == 64,
                         "signal context: fp_st offset");
ASTIA_I686_SIGNAL_ASSERT(__builtin_offsetof(astia_i686_signal_context_t, fp_xmm) == 144,
                         "signal context: fp_xmm offset");
ASTIA_I686_SIGNAL_ASSERT(sizeof(astia_i686_signal_context_t) == 272,
                         "signal context: size");

#undef ASTIA_I686_SIGNAL_ASSERT
