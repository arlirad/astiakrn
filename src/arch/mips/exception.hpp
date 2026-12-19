#pragma once

#define EXC_FRAME_AT 0x00
#define EXC_FRAME_V0 0x04
#define EXC_FRAME_V1 0x08
#define EXC_FRAME_A0 0x0c
#define EXC_FRAME_A1 0x10
#define EXC_FRAME_A2 0x14
#define EXC_FRAME_A3 0x18
#define EXC_FRAME_T0 0x1c
#define EXC_FRAME_T1 0x20
#define EXC_FRAME_T2 0x24
#define EXC_FRAME_T3 0x28
#define EXC_FRAME_T4 0x2c
#define EXC_FRAME_T5 0x30
#define EXC_FRAME_T6 0x34
#define EXC_FRAME_T7 0x38
#define EXC_FRAME_S0 0x3c
#define EXC_FRAME_S1 0x40
#define EXC_FRAME_S2 0x44
#define EXC_FRAME_S3 0x48
#define EXC_FRAME_S4 0x4c
#define EXC_FRAME_S5 0x50
#define EXC_FRAME_S6 0x54
#define EXC_FRAME_S7 0x58
#define EXC_FRAME_T8 0x5c
#define EXC_FRAME_T9 0x60
#define EXC_FRAME_LO 0x64
#define EXC_FRAME_HI 0x68
#define EXC_FRAME_RA 0x6c
#define EXC_FRAME_FP 0x70
#define EXC_FRAME_SP 0x74
#define EXC_FRAME_EPC 0x78
#define EXC_FRAME_CAUSE 0x7c
#define EXC_FRAME_STATUS 0x80
#define EXC_FRAME_BADVADDR 0x84
#define EXC_FRAME_RESERVED0 0x88
#define EXC_FRAME_RESERVED1 0x8c
#define EXC_FRAME_SIZE 0x90

#ifndef __ASSEMBLER__

#include <astia/common.hpp>

namespace astia::arch::mips::exception {
    struct exception_frame {
        u32 at;
        u32 v0;
        u32 v1;
        u32 a0;
        u32 a1;
        u32 a2;
        u32 a3;
        u32 t0;
        u32 t1;
        u32 t2;
        u32 t3;
        u32 t4;
        u32 t5;
        u32 t6;
        u32 t7;
        u32 s0;
        u32 s1;
        u32 s2;
        u32 s3;
        u32 s4;
        u32 s5;
        u32 s6;
        u32 s7;
        u32 t8;
        u32 t9;
        u32 lo;
        u32 hi;
        u32 ra;
        u32 fp;
        u32 sp;
        u32 epc;
        u32 cause;
        u32 status;
        u32 badvaddr;
        u32 reserved0;
        u32 reserved1;
    };

    inline constexpr u32 frame_offset_at        = EXC_FRAME_AT;
    inline constexpr u32 frame_offset_v0        = EXC_FRAME_V0;
    inline constexpr u32 frame_offset_v1        = EXC_FRAME_V1;
    inline constexpr u32 frame_offset_a0        = EXC_FRAME_A0;
    inline constexpr u32 frame_offset_a1        = EXC_FRAME_A1;
    inline constexpr u32 frame_offset_a2        = EXC_FRAME_A2;
    inline constexpr u32 frame_offset_a3        = EXC_FRAME_A3;
    inline constexpr u32 frame_offset_t0        = EXC_FRAME_T0;
    inline constexpr u32 frame_offset_t1        = EXC_FRAME_T1;
    inline constexpr u32 frame_offset_t2        = EXC_FRAME_T2;
    inline constexpr u32 frame_offset_t3        = EXC_FRAME_T3;
    inline constexpr u32 frame_offset_t4        = EXC_FRAME_T4;
    inline constexpr u32 frame_offset_t5        = EXC_FRAME_T5;
    inline constexpr u32 frame_offset_t6        = EXC_FRAME_T6;
    inline constexpr u32 frame_offset_t7        = EXC_FRAME_T7;
    inline constexpr u32 frame_offset_s0        = EXC_FRAME_S0;
    inline constexpr u32 frame_offset_s1        = EXC_FRAME_S1;
    inline constexpr u32 frame_offset_s2        = EXC_FRAME_S2;
    inline constexpr u32 frame_offset_s3        = EXC_FRAME_S3;
    inline constexpr u32 frame_offset_s4        = EXC_FRAME_S4;
    inline constexpr u32 frame_offset_s5        = EXC_FRAME_S5;
    inline constexpr u32 frame_offset_s6        = EXC_FRAME_S6;
    inline constexpr u32 frame_offset_s7        = EXC_FRAME_S7;
    inline constexpr u32 frame_offset_t8        = EXC_FRAME_T8;
    inline constexpr u32 frame_offset_t9        = EXC_FRAME_T9;
    inline constexpr u32 frame_offset_lo        = EXC_FRAME_LO;
    inline constexpr u32 frame_offset_hi        = EXC_FRAME_HI;
    inline constexpr u32 frame_offset_ra        = EXC_FRAME_RA;
    inline constexpr u32 frame_offset_fp        = EXC_FRAME_FP;
    inline constexpr u32 frame_offset_sp        = EXC_FRAME_SP;
    inline constexpr u32 frame_offset_epc       = EXC_FRAME_EPC;
    inline constexpr u32 frame_offset_cause     = EXC_FRAME_CAUSE;
    inline constexpr u32 frame_offset_status    = EXC_FRAME_STATUS;
    inline constexpr u32 frame_offset_badvaddr  = EXC_FRAME_BADVADDR;
    inline constexpr u32 frame_offset_reserved0 = EXC_FRAME_RESERVED0;
    inline constexpr u32 frame_offset_reserved1 = EXC_FRAME_RESERVED1;

    static_assert(sizeof(exception_frame) == EXC_FRAME_SIZE);
    static_assert(alignof(exception_frame) == 4);
    static_assert(__builtin_offsetof(exception_frame, at) == EXC_FRAME_AT);
    static_assert(__builtin_offsetof(exception_frame, v0) == EXC_FRAME_V0);
    static_assert(__builtin_offsetof(exception_frame, v1) == EXC_FRAME_V1);
    static_assert(__builtin_offsetof(exception_frame, a0) == EXC_FRAME_A0);
    static_assert(__builtin_offsetof(exception_frame, a1) == EXC_FRAME_A1);
    static_assert(__builtin_offsetof(exception_frame, a2) == EXC_FRAME_A2);
    static_assert(__builtin_offsetof(exception_frame, a3) == EXC_FRAME_A3);
    static_assert(__builtin_offsetof(exception_frame, t0) == EXC_FRAME_T0);
    static_assert(__builtin_offsetof(exception_frame, t1) == EXC_FRAME_T1);
    static_assert(__builtin_offsetof(exception_frame, t2) == EXC_FRAME_T2);
    static_assert(__builtin_offsetof(exception_frame, t3) == EXC_FRAME_T3);
    static_assert(__builtin_offsetof(exception_frame, t4) == EXC_FRAME_T4);
    static_assert(__builtin_offsetof(exception_frame, t5) == EXC_FRAME_T5);
    static_assert(__builtin_offsetof(exception_frame, t6) == EXC_FRAME_T6);
    static_assert(__builtin_offsetof(exception_frame, t7) == EXC_FRAME_T7);
    static_assert(__builtin_offsetof(exception_frame, s0) == EXC_FRAME_S0);
    static_assert(__builtin_offsetof(exception_frame, s1) == EXC_FRAME_S1);
    static_assert(__builtin_offsetof(exception_frame, s2) == EXC_FRAME_S2);
    static_assert(__builtin_offsetof(exception_frame, s3) == EXC_FRAME_S3);
    static_assert(__builtin_offsetof(exception_frame, s4) == EXC_FRAME_S4);
    static_assert(__builtin_offsetof(exception_frame, s5) == EXC_FRAME_S5);
    static_assert(__builtin_offsetof(exception_frame, s6) == EXC_FRAME_S6);
    static_assert(__builtin_offsetof(exception_frame, s7) == EXC_FRAME_S7);
    static_assert(__builtin_offsetof(exception_frame, t8) == EXC_FRAME_T8);
    static_assert(__builtin_offsetof(exception_frame, t9) == EXC_FRAME_T9);
    static_assert(__builtin_offsetof(exception_frame, lo) == EXC_FRAME_LO);
    static_assert(__builtin_offsetof(exception_frame, hi) == EXC_FRAME_HI);
    static_assert(__builtin_offsetof(exception_frame, ra) == EXC_FRAME_RA);
    static_assert(__builtin_offsetof(exception_frame, fp) == EXC_FRAME_FP);
    static_assert(__builtin_offsetof(exception_frame, sp) == EXC_FRAME_SP);
    static_assert(__builtin_offsetof(exception_frame, epc) == EXC_FRAME_EPC);
    static_assert(__builtin_offsetof(exception_frame, cause) == EXC_FRAME_CAUSE);
    static_assert(__builtin_offsetof(exception_frame, status) == EXC_FRAME_STATUS);
    static_assert(__builtin_offsetof(exception_frame, badvaddr) == EXC_FRAME_BADVADDR);
    static_assert(__builtin_offsetof(exception_frame, reserved0) == EXC_FRAME_RESERVED0);
    static_assert(__builtin_offsetof(exception_frame, reserved1) == EXC_FRAME_RESERVED1);

    inline constexpr u32 cause_branch_delay_bit     = 31;
    inline constexpr u32 cause_exception_code_shift = 2;
    inline constexpr u32 cause_exception_code_mask  = 0x1fu;
    inline constexpr u32 cause_iv_bit               = 23;
    inline constexpr u32 cause_ip7_bit              = 15;
    inline constexpr u32 status_ie_bit              = 0;
    inline constexpr u32 status_im7_bit             = 15;
    inline constexpr u32 status_bev_bit             = 22;

    inline constexpr u32 exception_code_interrupt  = 0;
    inline constexpr u32 exception_code_tlb_modify = 1;
    inline constexpr u32 exception_code_tlb_load   = 2;
    inline constexpr u32 exception_code_tlb_store  = 3;
    inline constexpr u32 exception_code_syscall    = 8;

    inline constexpr u32 general_exception_vector_offset = 0x180;
    inline constexpr u32 kernel_exception_base           = 0x80101000u;

    inline constexpr u32 exception_code(u32 cause) {
        return (cause >> cause_exception_code_shift) & cause_exception_code_mask;
    }

    inline constexpr bool cause_has_interrupt_pending(u32 cause) {
        return (cause & (1u << cause_ip7_bit)) != 0;
    }

    inline constexpr bool cause_has_iv(u32 cause) {
        return (cause & (1u << cause_iv_bit)) != 0;
    }

    inline constexpr bool cause_has_branch_delay(u32 cause) {
        return (cause & (1u << cause_branch_delay_bit)) != 0;
    }

    inline constexpr u32 cause_without_iv(u32 cause) {
        return cause & ~(1u << cause_iv_bit);
    }

    inline constexpr bool status_has_bev(u32 status) {
        return (status & (1u << status_bev_bit)) != 0;
    }

    inline constexpr u32 status_without_bev(u32 status) {
        return status & ~(1u << status_bev_bit);
    }

    inline constexpr bool status_has_timer_irq_enabled(u32 status) {
        return (status & (1u << status_im7_bit)) != 0;
    }
} // namespace astia::arch::mips::exception

namespace astia::arch::mips {
    /// Install the TLB entry for a refill fault (ExcCode 2/3).  Called from
    /// the general exception dispatcher after the frame was saved.
    bool handle_tlb_refill(u32 fault_address);
} // namespace astia::arch::mips

#endif
