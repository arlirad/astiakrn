#pragma once

#include <astia/arch/signal_context.h>
#include <astia/common.hpp>

// Compact user FP/SSE image for the i686 signal frame.
//
// The signal ABI cannot carry the whole 512-byte FXSAVE area, so the frame
// keeps the architectural control words, the eight 80-bit x87 registers and
// the eight XMM registers in a compact form.  The conversion lives here, not
// in context.cpp, so the host test compiles the exact shipping code: the
// FXSAVE/FXRSTOR instructions and the field copies behave the same in a
// 64-bit host process, while the rest of the i686 context TU is 32-bit-only.
namespace astia::arch {
    /// Snapshot the live x87/SSE state into the signal context.
    inline void capture_signal_fp(astia_i686_signal_context_t& saved) {
        // No initializer: FXSAVE writes every byte this function reads, and a
        // zeroed array would let an SSE-capable compiler clear the very XMM
        // registers the snapshot is meant to capture (the kernel TU is built
        // -mno-sse, the host test is not).
        alignas(16) u8 area[512];

        asm volatile("fxsave %0" : "=m"(area));

        __builtin_memcpy(&saved.fp_control, area + 0, 2);
        __builtin_memcpy(&saved.fp_status, area + 2, 2);
        __builtin_memcpy(&saved.fp_tag, area + 4, 2);
        __builtin_memcpy(&saved.mxcsr, area + 24, 4);

        for (u32 i = 0; i < 8; ++i) {
            __builtin_memcpy(saved.fp_st[i], area + 32 + i * 16, 10);
            __builtin_memcpy(saved.fp_xmm[i], area + 160 + i * 16, 16);
        }
    }

    /// Reload the x87/SSE image of a signal context into the live registers.
    inline void restore_signal_fp(const astia_i686_signal_context_t& saved) {
        alignas(16) u8 area[512]{};

        // The signal context is user-writable: MXCSR must be masked with
        // the CPU's own MXCSR_MASK before FXRSTOR, or a reserved bit (or an
        // unsupported FTZ/DAZ) raises #GP in ring 0.  The mask comes from
        // the live CPU, never from the user image.
        alignas(16) u8 current[512]{};

        asm volatile("fxsave %0" : "=m"(current));

        u32 mxcsr_mask = 0;

        __builtin_memcpy(&mxcsr_mask, current + 28, 4);

        if (mxcsr_mask == 0)
            mxcsr_mask = 0x0000FFBF; // architectural default

        const u32 mxcsr = saved.mxcsr & mxcsr_mask;

        __builtin_memcpy(area + 0, &saved.fp_control, 2);
        __builtin_memcpy(area + 2, &saved.fp_status, 2);
        __builtin_memcpy(area + 4, &saved.fp_tag, 2);
        __builtin_memcpy(area + 24, &mxcsr, 4);

        for (u32 i = 0; i < 8; ++i) {
            __builtin_memcpy(area + 32 + i * 16, saved.fp_st[i], 10);
            __builtin_memcpy(area + 160 + i * 16, saved.fp_xmm[i], 16);
        }

        asm volatile("fxrstor %0" : : "m"(area));
    }
} // namespace astia::arch
