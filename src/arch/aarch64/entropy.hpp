#pragma once

#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    /// Offer loader-provided random bytes (the FDT /chosen/rng-seed) to the
    /// platform entropy source.  They are consumed once by hardware_random().
    void install_boot_random_seed(const u8* bytes, usz length);
} // namespace astia::arch::aarch64
