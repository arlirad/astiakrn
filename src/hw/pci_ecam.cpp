#include <astia/hw/pci_ecam.hpp>

namespace astia::hw {
    namespace {
        struct region {
            pci_ecam_window window{};
            u64             first        = 0;
            u64             size         = 0;
            u64             virtual_base = 0;
            bool            used         = false;
        };

        region            regions[pci_ecam_max_windows]{};
        usz               region_count = 0;
        pci_ecam_unmap_fn unmap_fn     = nullptr;

        bool overlap(u64 first, u64 size, u64 other_first, u64 other_size) {
            return first < other_first ? other_first - first < size
                                       : first - other_first < other_size;
        }

        bool bus_ranges_overlap(const pci_ecam_window& left,
                                const pci_ecam_window& right) {
            return left.segment == right.segment && left.start_bus <= right.end_bus &&
                   right.start_bus <= left.end_bus;
        }

        const region* find_region(u16 segment, pci_bdf address) {
            for (usz index = 0; index < region_count; ++index) {
                const region& item = regions[index];

                if (item.used && item.window.segment == segment &&
                    address.bus >= item.window.start_bus &&
                    address.bus <= item.window.end_bus)
                    return &item;
            }

            return nullptr;
        }
    } // namespace

    bool pci_ecam_configure(span<const pci_ecam_window> windows, pci_ecam_map_fn map,
                            pci_ecam_unmap_fn unmap) {
        pci_ecam_reset();

        if (windows.empty() || windows.size() > pci_ecam_max_windows ||
            windows.data() == nullptr || map == nullptr || unmap == nullptr)
            return false;

        unmap_fn = unmap;

        for (usz index = 0; index < windows.size(); ++index) {
            const pci_ecam_window& window = windows[index];

            u64 first = 0;
            u64 size  = 0;

            if (pci_ecam_resolve(window, first, size) != pci_ecam_window_status::ok) {
                pci_ecam_reset();

                return false;
            }

            for (usz prior = 0; prior < index; ++prior) {
                const region& other = regions[prior];

                if (bus_ranges_overlap(window, other.window) ||
                    overlap(first, size, other.first, other.size)) {
                    pci_ecam_reset();

                    return false;
                }
            }

            u64 virtual_address = 0;

            if (!map(first, size, virtual_address)) {
                pci_ecam_reset();

                return false;
            }

            if (virtual_address == 0 || (virtual_address & (mm::page_size - 1)) != 0 ||
                virtual_address > ~u64{0} - (size - 1)) {
                unmap(virtual_address, size);
                pci_ecam_reset();

                return false;
            }

            regions[index] = {window, first, size, virtual_address, true};
            region_count   = index + 1;
        }

        return true;
    }

    void pci_ecam_reset() {
        for (usz index = region_count; index > 0; --index) {
            region& item = regions[index - 1];

            if (item.used && unmap_fn != nullptr)
                unmap_fn(item.virtual_base, item.size);

            item = {};
        }

        region_count = 0;
        unmap_fn     = nullptr;
    }

    bool pci_ecam_active() {
        return region_count != 0;
    }

    bool pci_ecam_read(u16 segment, pci_bdf address, u16 offset, u8 width, u32& value) {
        value = ~u32{0};

        const region* item = find_region(segment, address);

        if (item == nullptr)
            return false;

        u64 delta = 0;

        if (!pci_ecam_offset(item->window, address, offset, width, delta))
            return false;

        const auto* base =
            reinterpret_cast<const volatile u8*>(item->virtual_base + delta);

        switch (width) {
        case 1:
            value = *base;

            break;
        case 2:
            value = *reinterpret_cast<const volatile u16*>(base);

            break;
        case 4:
            value = *reinterpret_cast<const volatile u32*>(base);

            break;
        default:
            return false;
        }

        return true;
    }

    bool pci_ecam_write(u16 segment, pci_bdf address, u16 offset, u8 width, u32 value) {
        const region* item = find_region(segment, address);
        if (item == nullptr)
            return false;

        u64 delta = 0;

        if (!pci_ecam_offset(item->window, address, offset, width, delta))
            return false;

        auto* base = reinterpret_cast<volatile u8*>(item->virtual_base + delta);

        switch (width) {
        case 1:
            *base = static_cast<u8>(value);

            break;
        case 2:
            *reinterpret_cast<volatile u16*>(base) = static_cast<u16>(value);

            break;
        case 4:
            *reinterpret_cast<volatile u32*>(base) = value;

            break;
        default:
            return false;
        }

        return true;
    }

    bool pci_ecam_read32(pci_bdf address, u16 offset, u32& value) {
        return pci_ecam_read(0, address, offset, 4, value);
    }

    bool pci_ecam_write32(pci_bdf address, u16 offset, u32 value) {
        return pci_ecam_write(0, address, offset, 4, value);
    }
} // namespace astia::hw
