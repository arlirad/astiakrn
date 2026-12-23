#pragma once

#include <astia/common.hpp>

// Small CPU control surface for the ARMv7-A stage: interrupt masking,
// barriers, and the vector-base register.
namespace astia::arch::armv7::cpu {
    inline void interrupts() {
        __asm__ volatile("cpsie i" ::: "memory");
    }

    inline void nointerrupts() {
        __asm__ volatile("cpsid i" ::: "memory");
    }

    inline void halt() {
        __asm__ volatile("wfi");
    }

    inline void relax() {
        __asm__ volatile("yield");
    }

    inline void data_sync_barrier() {
        __asm__ volatile("dsb");
    }

    inline void data_memory_barrier() {
        __asm__ volatile("dmb");
    }

    inline void instruction_sync_barrier() {
        __asm__ volatile("isb");
    }

    inline u32 read_cpsr() {
        u32 value = 0;

        __asm__ volatile("mrs %0, cpsr" : "=r"(value));

        return value;
    }

    /// Install the exception vector table (VBAR, CP15 c12).  Available on
    /// ARMv7-A cores with the Security Extensions, which covers Cortex-A8 and
    /// Cortex-A15.
    inline void install_vector_base(const void* table) {
        // The vector table is ARM code: with SCTLR.TE (Thumb exception
        // enable) set - some loaders leave it that way - exceptions would
        // enter in Thumb state and the first IRQ would execute garbage and
        // hang the board silently.  Force ARM exception entry.
        u32 sctlr = 0;

        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));

        sctlr &= ~(1u << 30);

        __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(sctlr) : "memory");

        __asm__ volatile("mcr p15, 0, %0, c12, c0, 0"
                         :
                         : "r"(reinterpret_cast<u32>(table))
                         : "memory");
        instruction_sync_barrier();
    }

    /// Read back the installed exception vector base (VBAR, CP15 c12).  A
    /// boot path that clears SCTLR.V must have VBAR live before the MMU is
    /// enabled; the readback is the marker that proves it.
    inline u32 read_vector_base() {
        u32 value = 0;

        __asm__ volatile("mrc p15, 0, %0, c12, c0, 0" : "=r"(value));

        return value;
    }
} // namespace astia::arch::armv7::cpu
