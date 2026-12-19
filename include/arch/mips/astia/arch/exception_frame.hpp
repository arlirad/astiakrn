#pragma once

#include <astia/common.hpp>

// O32 exception frame.  The assembly in src/arch/mips/exception.S owns this
// layout; keep the two in sync when a register is added.  The frame is built
// on the dedicated exception stack, so `sp` here is the interrupted stack.
namespace astia::arch::mips {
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

    inline constexpr u32 exception_frame_size = 0x90;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);

    inline constexpr u32 cause_exception_code_shift = 2;
    inline constexpr u32 cause_exception_code_mask  = 0x1fu;
    inline constexpr u32 cause_branch_delay_bit     = 31;
    inline constexpr u32 exception_code_interrupt   = 0;
    inline constexpr u32 exception_code_tlb_modify  = 1;
    inline constexpr u32 exception_code_tlb_load    = 2;
    inline constexpr u32 exception_code_tlb_store   = 3;
    inline constexpr u32 exception_code_syscall     = 8;

    constexpr u32 exception_code(u32 cause) {
        return (cause >> cause_exception_code_shift) & cause_exception_code_mask;
    }

    constexpr bool cause_has_branch_delay(u32 cause) {
        return (cause & (1u << cause_branch_delay_bit)) != 0;
    }

    /// Install the TLB entry for a refill fault (ExcCode 2/3).
    bool handle_tlb_refill(u32 fault_address);
} // namespace astia::arch::mips
