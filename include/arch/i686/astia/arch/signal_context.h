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
 *                   [esp+16]  this structure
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
} astia_i686_signal_context_t;
