#pragma once

#include <astia/arch/mmio.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/common.hpp>

namespace astia::arch::aarch64 {
    inline constexpr u32 max_pci_mmio_windows = 4;

    /// Live BAR mappings the identity mapper can track at once.
    inline constexpr u32 max_pci_mmio_reservations = 128;

    /// Attributes for non-prefetchable BARs: Device-nGnRnE (MAIR Attr0),
    /// read/write, never executable.
    inline constexpr page_flags pci_mmio_device_flags =
        page_flags::present | page_flags::writable | page_flags::device |
        page_flags::no_execute;

    /// Attributes for prefetchable BARs: Normal Non-cacheable (MAIR Attr2),
    /// read/write, never executable.
    inline constexpr page_flags pci_mmio_prefetchable_flags =
        page_flags::present | page_flags::writable | page_flags::cache_disable |
        page_flags::no_execute;

    /// Publish the PCI host bridge's memory windows.  The PCI BAR mapper
    /// accepts a BAR only inside one of them; an empty set refuses every
    /// mapping outside an already-mapped range (fail closed).  Resets the
    /// live reservation ledger.
    void set_pci_mmio_windows(const astia::arch::pci_mmio_window* windows, u32 count);
} // namespace astia::arch::aarch64
