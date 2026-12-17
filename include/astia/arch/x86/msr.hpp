#pragma once

#include <astia/common.hpp>

// Model-specific registers, shared by every x86 port.  RDMSR/WRMSR are one
// instruction each and identical in 32- and 64-bit mode; the MSR number is a
// 32-bit immediate held in ECX, the value is EDX:EAX.
//
// Note: an MSR whose value does not fit EDX:EAX (WRMSR truncates) is a
// hardware-wide fact, not an LP64 one - the accessors are u64 on both ports.

namespace astia::arch::x86 {
    inline u64 rdmsr(u32 msr) {
        u32 lo = 0;
        u32 hi = 0;

        asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));

        return (static_cast<u64>(hi) << 32) | lo;
    }

    inline void wrmsr(u32 msr, u64 value) {
        const u32 lo = static_cast<u32>(value);
        const u32 hi = static_cast<u32>(value >> 32);

        asm volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(msr));
    }
} // namespace astia::arch::x86
