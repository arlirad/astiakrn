#pragma once

#include <astia/arch/page_flags.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    struct mmio_window_bounds {
        vaddr_t base;
        vaddr_t limit;
    };

    /// One CPU-address MMIO window of a PCI host bridge, as described by
    /// firmware (device-tree `ranges` or equivalent).
    struct pci_mmio_window {
        u64 base = 0;
        u64 size = 0;
    };

    mmio_window_bounds mmio_window();

    /// Virtual window for PCI BARs whose physical address cannot use the
    /// direct map (`kernel_base + phys`). `base` is page aligned and `limit`
    /// is exclusive; {0, 0} when the architecture has no such window.
    mmio_window_bounds pci_high_window();

    /// Strict uncached device MMIO flags. PCD+PWT with the PAT bit clear
    /// selects PAT entry 3, which is UC under the reset-compatible IA32_PAT.
    constexpr page_flags mmio_device_page_flags() {
        return page_flags::present | page_flags::writable | page_flags::cache_disable |
               page_flags::write_through;
    }

    /// True when the CPU supports PAT entry 4 as write-combining memory.
    bool write_combining_supported();

    /// Write-combining mapping for a linear framebuffer. The renderer only
    /// writes pixels, and WC keeps those writes off the uncached slow path.
    constexpr page_flags framebuffer_page_flags() {
        return page_flags::present | page_flags::writable | page_flags::no_execute |
               page_flags::write_combining;
    }

    enum class mmio_conflict_status {
        absent,
        direct_mapped,
        pci_owned,
        generic_owned,
        aliased,
        out_of_range,
    };

    constexpr mmio_conflict_status mmio_conflict_status_for(bool pci_owned,
                                                            bool generic_owned,
                                                            bool direct_mapped,
                                                            bool aliased) {
        if (pci_owned)
            return mmio_conflict_status::pci_owned;

        if (generic_owned)
            return mmio_conflict_status::generic_owned;

        if (direct_mapped)
            return mmio_conflict_status::direct_mapped;

        if (aliased)
            return mmio_conflict_status::aliased;

        return mmio_conflict_status::absent;
    }

    enum class mmio_reserve_result {
        ok,
        busy,
        full,
        invalid,
    };

    /// Classify a page-aligned physical extent for direct-map borrowing.
    /// Atomic with PCI BAR map/unmap: a reserved extent must not be borrowed
    /// without ownership.
    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes);

    /// Reserve a page-aligned physical extent for an MMIO-window mapping.
    /// Atomic with PCI BAR map/unmap and other generic reservations.
    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address);

    /// Release a generic reservation by its exact virtual address and size.
    /// False when no matching generic reservation is live; nothing changes.
    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes);

    /// Result of mapping an owning PCI BAR: both addresses are published so
    /// callers never have to infer one from the other (a BAR above the direct
    /// map gets a virtual address unrelated to its physical one).
    struct pci_mmio_mapping {
        u64 physical        = 0;
        u64 virtual_address = 0;
        u64 mapped_base     = 0;
        u64 size            = 0;
    };

    /// Map an owning PCI BAR through the fail-closed arch PCI mapper.
    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping);

    /// Release an owning PCI BAR mapping returned by `pci_mmio_map`.
    void pci_mmio_unmap(u64 virtual_address, u64 size);
} // namespace astia::arch
