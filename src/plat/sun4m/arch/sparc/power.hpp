#pragma once

#include <astia/common.hpp>

// Slavio power control on the sun4m SS-5: a byte write of 0x01 to the
// software power-down register stops QEMU.
namespace astia::plat::sparc_sun4m::power {
    inline constexpr u8 power_off = 0x01;

    /// Power the machine off and park the CPU.
    [[noreturn]] void power_down();
} // namespace astia::plat::sparc_sun4m::power
