#pragma once

#include <stddef.h>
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

/* ABI pins: the signal entry and the sigreturn path consume these frames by
 * offset.  Never reorder or resize a field without updating that assembly.
 * (The C sources build as C89, so a negative-size array is the assert.) */
#define ASTIA_X86_64_FX_ABI(field, offset)   \
    typedef char astia_x86_64_fx_abi_##field \
        [(offsetof(astia_x86_64_fx_t, field) == (offset)) ? 1 : -1]

ASTIA_X86_64_FX_ABI(fcw, 0);
ASTIA_X86_64_FX_ABI(fsw, 2);
ASTIA_X86_64_FX_ABI(ftw, 4);
ASTIA_X86_64_FX_ABI(fop, 6);
ASTIA_X86_64_FX_ABI(fip, 8);
ASTIA_X86_64_FX_ABI(fdp, 16);
ASTIA_X86_64_FX_ABI(mxcsr, 24);
ASTIA_X86_64_FX_ABI(mxcsr_mask, 28);
ASTIA_X86_64_FX_ABI(st, 32);
ASTIA_X86_64_FX_ABI(xmm, 160);

typedef char astia_x86_64_fx_abi_size[(sizeof(astia_x86_64_fx_t) == 512) ? 1 : -1];

#define ASTIA_X86_64_SIGNAL_ABI(field, offset)   \
    typedef char astia_x86_64_signal_abi_##field \
        [(offsetof(astia_x86_64_signal_context_t, field) == (offset)) ? 1 : -1]

ASTIA_X86_64_SIGNAL_ABI(rax, 0);
ASTIA_X86_64_SIGNAL_ABI(rdi, 40);
ASTIA_X86_64_SIGNAL_ABI(r15, 104);
ASTIA_X86_64_SIGNAL_ABI(rbp, 112);
ASTIA_X86_64_SIGNAL_ABI(rip, 120);
ASTIA_X86_64_SIGNAL_ABI(rsp, 128);
ASTIA_X86_64_SIGNAL_ABI(rflags, 136);
ASTIA_X86_64_SIGNAL_ABI(blocked, 144);
ASTIA_X86_64_SIGNAL_ABI(reserved, 148);
ASTIA_X86_64_SIGNAL_ABI(fault_rip, 152);
ASTIA_X86_64_SIGNAL_ABI(fx, 160);

typedef char astia_x86_64_signal_abi_size
    [(sizeof(astia_x86_64_signal_context_t) == 160 + sizeof(astia_x86_64_fx_t)) ? 1 : -1];
