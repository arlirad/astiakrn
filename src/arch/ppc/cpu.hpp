#pragma once

#include <astia/common.hpp>

// Book E PowerPC (e500) machine state.  Everything here is a thin inline
// wrapper over one instruction so the arch code reads as named operations
// instead of raw mnemonics.
namespace astia::arch::ppc {
    // MSR bits, numbered from the LSB of the 32-bit register (the e500
    // manual numbers them MSB-first; MSR[PR] there is bit 17, here bit 14).
    inline constexpr u32 msr_recoverable        = 1u << 1;  // RI
    inline constexpr u32 msr_data_space         = 1u << 4;  // DS
    inline constexpr u32 msr_instruction_space  = 1u << 5;  // IS
    inline constexpr u32 msr_problem_state      = 1u << 14; // PR
    inline constexpr u32 msr_external_interrupt = 1u << 15; // EE

    /// Bits a problem-state image must carry: problem state, both
    /// translation-space selects (the user TLB1 windows are tagged space 1),
    /// external interrupts open (the decrementer preempts user threads), and
    /// RI set (an exception taken with RI clear can checkstop the CPU).
    inline constexpr u32 user_msr_required = msr_recoverable | msr_data_space |
                                             msr_instruction_space | msr_problem_state |
                                             msr_external_interrupt;

    /// The MSR a ring-3 image runs with, given the kernel's current MSR.
    /// Used to enter user mode and to decide which SRR1 images the signal
    /// restore path may load.
    inline constexpr u32 user_msr(u32 kernel_msr) {
        return kernel_msr | user_msr_required;
    }

    inline u32 read_msr() {
        u32 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        return value;
    }

    inline void write_msr(u32 value) {
        asm volatile("mtmsr %0" : : "r"(value) : "memory");
    }

    inline void instruction_sync() {
        asm volatile("isync" : : : "memory");
    }

    inline void memory_sync() {
        asm volatile("msync" : : : "memory");
    }

    template <u32 Spr>
    inline u32 read_spr() {
        u32 value = 0;

        asm volatile("mfspr %0, %1" : "=r"(value) : "i"(Spr));

        return value;
    }

    template <u32 Spr>
    inline void write_spr(u32 value) {
        asm volatile("mtspr %0, %1" : : "i"(Spr), "r"(value) : "memory");
    }

    /// Park the CPU forever.  Used after a fatal boot error and after the
    /// final proof marker.
    [[noreturn]] inline void halt() {
        while (true) {
            asm volatile("nop");
        }
    }
} // namespace astia::arch::ppc
