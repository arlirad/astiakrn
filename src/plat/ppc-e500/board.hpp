#pragma once

#include <astia/common.hpp>

// QEMU ppce500 platform constants.  The boot stage prefers the values it
// reads from the device tree; these only make the first diagnostic possible
// when the DTB is missing or malformed.
namespace astia::plat::ppc_e500 {
    /// Effective-address window chosen for the CCSR (the DTB describes the
    /// CCSR at a 36-bit physical address).
    inline constexpr u32 ccsr_effective_base = 0xE0000000;

    inline constexpr u64 ccsr_physical_base = 0xFE0000000ull;
    inline constexpr u32 ccsr_size          = 0x00100000;

    inline constexpr u32 uart_offset   = 0x4500;
    inline constexpr u32 uart_clock_hz = 400000000;
    inline constexpr u32 timebase_hz   = 400000000;

    /// QEMU's default ppce500 RAM size used when the DTB is unavailable.
    inline constexpr u64 fallback_ram_size = 0x08000000;
} // namespace astia::plat::ppc_e500
