#pragma once

#include <astia/common.hpp>

namespace astia::arch::ppc {
    /// Offer loader-provided random bytes (the FDT /chosen/rng-seed) to the
    /// platform entropy source.  hardware_random() consumes them once.
    void install_boot_random_seed(const u8* bytes, usz length);
} // namespace astia::arch::ppc
