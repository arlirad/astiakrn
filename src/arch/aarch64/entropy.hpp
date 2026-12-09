#pragma once

#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    /// Offer loader-provided random bytes (the FDT /chosen/rng-seed) to the
    /// platform entropy source.  They are consumed once by hardware_random().
    void install_boot_random_seed(const u8* bytes, usz length);

    /// Publish the PL031 data register so wall_clock() can read it.
    void install_wall_clock(u64 base);
} // namespace astia::arch::aarch64
