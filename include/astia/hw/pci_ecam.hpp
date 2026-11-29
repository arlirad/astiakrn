#pragma once

#include <astia/arch/pci_config.hpp>
#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::hw {
    using pci_bdf = arch::pci_bdf;

    inline constexpr u64 pci_ecam_bus_bytes      = 1ull << 20;
    inline constexpr u64 pci_ecam_device_bytes   = 1ull << 15;
    inline constexpr u64 pci_ecam_function_bytes = 1ull << 12;
    inline constexpr u16 pci_ecam_function_size  = 0x1000;
    inline constexpr usz pci_ecam_max_windows    = 16;

    /// One MCFG allocation structure. `base` is the processor-relative ECAM
    /// base for bus 0 of the segment (PCI Firmware Specification 3.3, 4.1.2).
    struct pci_ecam_window {
        u64 base      = 0;
        u16 segment   = 0;
        u8  start_bus = 0;
        u8  end_bus   = 0;
    };

    enum class pci_ecam_window_status : u8 {
        ok,
        bad_bus_range,
        misaligned_base,
        address_overflow,
    };

    /// Resolve a validated MCFG window to the physical extent that must be
    /// mapped. The base is bus-0-relative, so the first mapped byte is
    /// `base + start_bus * 1MiB`. Only the minimum 1MiB ECAM bus-window
    /// alignment is enforced; a full 256MiB segment alignment is not
    /// required because firmware may describe partial bus ranges.
    constexpr pci_ecam_window_status pci_ecam_resolve(const pci_ecam_window& window,
                                                      u64& first, u64& size) {
        first = 0;
        size  = 0;

        if (window.start_bus > window.end_bus)
            return pci_ecam_window_status::bad_bus_range;

        if ((window.base & (pci_ecam_bus_bytes - 1)) != 0)
            return pci_ecam_window_status::misaligned_base;

        const u64 start_offset = static_cast<u64>(window.start_bus) * pci_ecam_bus_bytes;

        if (window.base > ~u64{0} - start_offset)
            return pci_ecam_window_status::address_overflow;

        first = window.base + start_offset;
        size  = (static_cast<u64>(window.end_bus) - window.start_bus + 1) *
               pci_ecam_bus_bytes;

        if (first > ~u64{0} - (size - 1))
            return pci_ecam_window_status::address_overflow;

        return pci_ecam_window_status::ok;
    }

    /// Checked ECAM register offset inside one mapped window. Bounds are the
    /// 4 KiB function window and the requested access width; the bus must be
    /// in the MCFG entry's start/end range and the access must be aligned.
    constexpr bool pci_ecam_offset(const pci_ecam_window& window, pci_bdf address,
                                   u16 offset, u8 width, u64& value) {
        value = 0;

        if (!address.valid())
            return false;

        if (address.bus < window.start_bus || address.bus > window.end_bus)
            return false;

        if (width != 1 && width != 2 && width != 4)
            return false;

        if ((offset & (width - 1)) != 0)
            return false;

        if (offset >= pci_ecam_function_size || width > pci_ecam_function_size - offset)
            return false;

        value = (static_cast<u64>(address.bus - window.start_bus) << 20) |
                (static_cast<u64>(address.device) << 15) |
                (static_cast<u64>(address.function) << 12) | offset;

        return true;
    }

    using pci_ecam_map_fn   = bool (*)(u64 physical, u64 size, u64& virtual_address);
    using pci_ecam_unmap_fn = void (*)(u64 virtual_address, u64 size);

    /// Map every window once and retain the resulting virtual bases. Any
    /// malformed, overlapping, or unmappable window rejects the whole set;
    /// already-mapped windows are released before returning false.
    bool pci_ecam_configure(span<const pci_ecam_window> windows, pci_ecam_map_fn map,
                            pci_ecam_unmap_fn unmap);

    /// Release every retained ECAM mapping.
    void pci_ecam_reset();

    bool pci_ecam_active();

    /// Width-checked ECAM access for a specific segment. False means no
    /// configured window matches or the access is out of bounds.
    bool pci_ecam_read(u16 segment, pci_bdf address, u16 offset, u8 width, u32& value);
    bool pci_ecam_write(u16 segment, pci_bdf address, u16 offset, u8 width, u32 value);

    /// Segment 0 wrappers used by the PCI configuration backend. `pci_bdf`
    /// carries no segment, so non-zero MCFG segments are not selected here.
    bool pci_ecam_read32(pci_bdf address, u16 offset, u32& value);
    bool pci_ecam_write32(pci_bdf address, u16 offset, u32 value);
} // namespace astia::hw
