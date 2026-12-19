#pragma once

#include <stdint.h>

/* The 512-byte FXSAVE area (Intel SDM Vol. 1, 10.5.1) carried by the signal
 * frame: x87, XMM0-15 and MXCSR.  FXSAVE/FXRSTOR fix the byte offsets, so the
 * fields are spelled out instead of an opaque blob. */
typedef struct astia_x86_64_fx {
    uint16_t fcw;
    uint16_t fsw;
    uint8_t  ftw;
    uint8_t  reserved0;
    uint16_t fop;
    uint64_t fip;
    uint64_t fdp;
    uint32_t mxcsr;
    uint32_t mxcsr_mask;
    uint8_t  st[8][16];
    uint8_t  xmm[16][16];
    uint8_t  reserved1[96];
} astia_x86_64_fx_t;

/* The x86_64 signal frame: general registers, the interrupted rip/rsp/rflags,
 * the blocked mask, the faulting instruction, and the FXSAVE area.  The FX
 * area must stay 16-byte aligned for FXSAVE/FXRSTOR; it follows the 160-byte
 * GPR image, and the whole frame is aligned so that offset stays aligned. */
typedef struct astia_x86_64_signal_context {
    uint64_t          rax, rbx, rcx, rdx, rsi, rdi;
    uint64_t          r8, r9, r10, r11, r12, r13, r14, r15, rbp;
    uint64_t          rip, rsp, rflags;
    uint32_t          blocked;
    uint32_t          reserved;
    uint64_t          fault_rip;
    astia_x86_64_fx_t fx __attribute__((aligned(16)));
} astia_x86_64_signal_context_t;

#if defined(__cplusplus)
static_assert(sizeof(astia_x86_64_fx_t) == 512);
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(astia_x86_64_fx_t) == 512, "FXSAVE area is 512 bytes");
#endif
