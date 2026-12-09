#pragma once

#include <stdint.h>

/* The x86_64 signal frame: general registers, the interrupted rip/rsp/rflags,
 * the blocked mask and the faulting instruction. */
typedef struct astia_x86_64_signal_context {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, rbp;
    uint64_t rip, rsp, rflags;
    uint32_t blocked;
    uint32_t reserved;
    uint64_t fault_rip;
} astia_x86_64_signal_context_t;
