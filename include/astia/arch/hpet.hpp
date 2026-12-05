#pragma once

#include <astia/common.hpp>

namespace astia::arch::hpet {
    /// Map and validate the HPET MMIO window from the ACPI HPET table.
    /// Returns false when the base is invalid, the mapping fails, or the
    /// capabilities report a zero period.
    bool initialize(u64 physical_base);

    bool available();

    /// Main counter value.  Masked to 32 bits when the block is not
    /// 64-bit capable.
    u64 read_counter();

    /// Main counter frequency in hertz (1e15 / period in femtoseconds).
    u64 frequency_hz();

    /// Nanoseconds elapsed since `start_counter`.
    u64 elapsed_ns(u64 start_counter);

    /// Nanoseconds since the HPET counter was initialized.
    u64 uptime_ns();

    u32  comparators();
    bool counter_64();
} // namespace astia::arch::hpet
