#pragma once

#include <astia/common.hpp>

// Book E PowerPC (e500) machine state.  Everything here is a thin inline
// wrapper over one instruction so the arch code reads as named operations
// instead of raw mnemonics.
namespace astia::arch::ppc {
    inline constexpr u32 msr_external_interrupt = 1u << 15;
    inline constexpr u32 msr_instruction_space  = 1u << 5;
    inline constexpr u32 msr_data_space         = 1u << 4;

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
