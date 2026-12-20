#pragma once

#include <astia/common.hpp>

namespace astia::arch::armv7 {
    /// Offer loader-provided random bytes (the FDT /chosen/rng-seed) to the
    /// platform entropy source.  hardware_random() consumes them once.
    void install_boot_random_seed(const u8* bytes, usz length);

    /// Whether a loader seed is still available for hardware_random().
    bool boot_random_seed_available();

    /// Publish the PL031 data register so wall_clock() can read the time.
    void install_wall_clock(u64 base);
} // namespace astia::arch::armv7
