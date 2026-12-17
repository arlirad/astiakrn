#pragma once

#include <stdint.h>

/* The i686 signal frame: general registers, the interrupted eip/esp/eflags,
 * the blocked mask and the faulting instruction.  32-bit pointers keep the
 * whole frame well inside astia::arch::max_signal_context_bytes. */
typedef struct astia_i686_signal_context {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint32_t eip, esp, eflags;
    uint32_t blocked;
    uint32_t fault_eip;
} astia_i686_signal_context_t;
