#pragma once

#include <astia/common.hpp>

namespace astia::arch::x86_64::tsc {
    /// Read the invariant TSC.
    u64 read();

    /// Calibrate from a TSC delta measured over `elapsed_ns`.  The TSC
    /// epoch is the start of that window, so uptime_ns() continues from
    /// the calibration interval rather than jumping back to zero.
    void calibrate(u64 elapsed_ns, u64 start, u64 end);

    /// PIT-based calibration for the no-LAPIC path.  Programs a PIT
    /// one-shot and restores nothing; the caller starts the periodic PIT
    /// afterwards.
    bool calibrate_pit();

    bool available();
    u64  frequency_hz();
    u64  uptime_ns();
} // namespace astia::arch::x86_64::tsc
