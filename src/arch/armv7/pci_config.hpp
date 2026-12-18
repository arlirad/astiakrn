#pragma once

#include <astia/common.hpp>

namespace astia::arch::armv7 {
    /// Publish the PCIe ECAM window parsed from the device tree.  Until this
    /// is called every configuration read returns the "no device" value.
    void set_pci_ecam(u64 base, u64 size, u8 bus_start, u8 bus_end);

    /// Publish the 32-bit MMIO window BAR addresses are assigned from on a
    /// firmware-less boot.
    void set_pci_mmio_window(u64 base, u64 size);

    /// Bump-allocate one BAR of `size` bytes (power of two) inside the
    /// published MMIO window.
    bool assign_pci_bar(u64 size, u64& address);
} // namespace astia::arch::armv7
