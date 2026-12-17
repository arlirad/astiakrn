#pragma once

#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    inline constexpr u32 max_pci_mmio_windows = 4;

    /// One CPU-address PCI MMIO window from the host bridge `ranges`.
    struct pci_mmio_window {
        u64 base = 0;
        u64 size = 0;
    };

    /// Publish the PCI host bridge's memory windows.  The PCI BAR mapper
    /// accepts a BAR only inside one of them; an empty set refuses every
    /// mapping (fail closed).
    void set_pci_mmio_windows(const pci_mmio_window* windows, u32 count);
} // namespace astia::arch::aarch64
