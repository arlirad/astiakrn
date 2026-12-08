#pragma once

#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    /// Configure the PCI ECAM window used by `pci_config_*()`.  The boot stage
    /// calls this from the FDT `pci-host-ecam-generic` node before enumeration.
    void set_pci_ecam(u64 base, u64 size, u8 bus_start, u8 bus_end);
} // namespace astia::arch::aarch64
