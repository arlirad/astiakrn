#pragma once

#include <astia/common.hpp>

// Small integer bit helpers.  They are header-only and freestanding: no
// libgcc helper calls and no host <bit> dependency.
namespace astia::bit {
    /// Number of trailing zero bits; 64 for zero.
    [[gnu::always_inline]] inline u32 countr_zero(u64 value) {
        return value == 0 ? 64 : static_cast<u32>(__builtin_ctzll(value));
    }

    /// Number of leading zero bits; 64 for zero.
    [[gnu::always_inline]] inline u32 countl_zero(u64 value) {
        return value == 0 ? 64 : static_cast<u32>(__builtin_clzll(value));
    }

    /// Population count.  The SWAR fallback is branch-free and avoids the
    /// libgcc __popcountdi2 call the freestanding kernel cannot link; a
    /// target built with POPCNT uses the one instruction form instead.
    [[gnu::always_inline]] inline u32 popcount(u64 value) {
#if defined(__POPCNT__)
        return static_cast<u32>(__builtin_popcountll(value));
#else
        value = value - ((value >> 1) & 0x5555'5555'5555'5555ull);
        value = (value & 0x3333'3333'3333'3333ull) +
                ((value >> 2) & 0x3333'3333'3333'3333ull);
        value = (value + (value >> 4)) & 0x0f0f'0f0f'0f0f'0f0full;

        return static_cast<u32>((value * 0x0101'0101'0101'0101ull) >> 56);
#endif
    }
} // namespace astia::bit
