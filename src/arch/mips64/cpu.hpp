#pragma once

#include <astia/common.hpp>

// Small CPU control surface for the MIPS64 stage: low-power waits and the
// CP0 state the bring-up diagnostics print.
namespace astia::arch::mips64::cpu {
    /// WAIT: stop the pipeline until an interrupt is pending.  The encoding is
    /// in the NOP space of pre-MIPS64r2 cores, so it is safe everywhere.
    inline void wait() {
        __asm__ volatile("wait");
    }

    inline void relax() {
        __asm__ volatile("nop");
    }

    /// CP0 Status, the exception/interrupt mode register.
    inline u32 status() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $12" : "=r"(value));

        return value;
    }

    /// CP0 EBase (register 15, select 1): the exception vector base.
    inline u32 ebase() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $15, 1" : "=r"(value));

        return value;
    }

    /// CP0 EPC: the return address of the exception in progress.
    inline u64 epc() {
        u64 value = 0;

        __asm__ volatile("dmfc0 %0, $14" : "=r"(value));

        return value;
    }

    /// CP0 EPC write: a handler uses it to skip the faulting instruction
    /// (syscall) before returning through ERET.
    inline void set_epc(u64 value) {
        __asm__ volatile("dmtc0 %0, $14" : : "r"(value) : "memory");
        __asm__ volatile("ehb");
    }
} // namespace astia::arch::mips64::cpu
