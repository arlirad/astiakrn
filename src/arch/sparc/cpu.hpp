#pragma once

#include <astia/common.hpp>

// SPARC V8 CPU control surface for the early stage: PSR access, trap-table
// base, window state, and the halt loop.  The PSR fields follow the SPARC V8
// manual, chapter 4 (PSR layout): CWP[4:0], ET[5], PS[6], S[7], PIL[11:8].
namespace astia::arch::sparc::cpu {
    inline constexpr u32 psr_cwp_mask = 0x0000001f;
    inline constexpr u32 psr_et       = 0x00000020;
    inline constexpr u32 psr_pil_mask = 0x00000f00;

    inline u32 read_psr() {
        u32 value = 0;

        __asm__ volatile("rd %%psr, %0" : "=r"(value));

        return value;
    }

    inline void write_psr(u32 value) {
        __asm__ volatile("wr %0, %%psr" : : "r"(value) : "memory");
        // PSR writes need three instructions before their effects are visible.
        __asm__ volatile("nop; nop; nop");
    }

    inline u32 read_wim() {
        u32 value = 0;

        __asm__ volatile("rd %%wim, %0" : "=r"(value));

        return value;
    }

    inline u32 read_tbr() {
        u32 value = 0;

        __asm__ volatile("rd %%tbr, %0" : "=r"(value));

        return value;
    }

    inline void write_tbr(u32 value) {
        __asm__ volatile("wr %0, %%tbr" : : "r"(value) : "memory");
        __asm__ volatile("nop; nop; nop");
    }

    inline u32 read_tpc() {
        u32 value = 0;

        __asm__ volatile("rd %%tpc, %0" : "=r"(value));

        return value;
    }

    inline u32 read_tnpc() {
        u32 value = 0;

        __asm__ volatile("rd %%tnpc, %0" : "=r"(value));

        return value;
    }

    /// Mask every interrupt by raising PIL to 15.
    inline void disable_interrupts() {
        u32 psr = read_psr();

        write_psr((psr & ~psr_pil_mask) | psr_pil_mask);
    }

    /// Clear PIL and enable traps.
    inline void enable_interrupts() {
        u32 psr = read_psr();

        write_psr((psr & ~psr_pil_mask) | psr_et);
    }

    /// Mark every window valid before a fatal path prints.  The stage never
    /// returns after this, so losing the ring invariant is acceptable and the
    /// handler gets the whole register file for its diagnostics.
    inline void abandon_windows() {
        __asm__ volatile("wr %%g0, %%wim\n\tnop\n\tnop\n\tnop" ::: "memory");
    }

    inline void store_barrier() {
        __asm__ volatile("stbar" ::: "memory");
    }

    [[noreturn]] inline void halt() {
        while (true) {
            __asm__ volatile("nop");
        }
    }
} // namespace astia::arch::sparc::cpu
