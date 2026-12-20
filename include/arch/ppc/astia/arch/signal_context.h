#pragma once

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
