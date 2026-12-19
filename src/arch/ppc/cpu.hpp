#pragma once

#include <astia/common.hpp>

#include "msr.hpp"

// Book E PowerPC (e500) machine state.  Everything here is a thin inline
// wrapper over one instruction so the arch code reads as named operations
// instead of raw mnemonics.
namespace astia::arch::ppc {
    /// Book E SPR the trap path shares with vectors.S: SPRG3 holds the
    /// current thread's kernel stack top (`.set SPRG3, 275` there).
    inline constexpr u32 spr_sprg3 = 275;

    /// The MSR a ring-3 image runs with, given the kernel's current MSR.
    /// Only bits in the fixed user-image allowlist survive: sigreturn
    /// validates restored images against that same policy, so user entry and
    /// restore must agree on the set.  Kernel state outside it (exception
    /// prefix, machine-check/critical enables, FP) is not part of a user
    /// image.
    inline constexpr u32 user_msr(u32 kernel_msr) {
        return (kernel_msr & user_msr_allowlist) | user_msr_required;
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
