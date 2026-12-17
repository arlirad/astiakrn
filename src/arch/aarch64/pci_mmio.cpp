// PCI MMIO BAR mapping for the AArch64 identity kernel map.
//
// The kernel map is a single identity-mapped address space (VA == PA), so a
// BAR is mapped at its own physical address with Device-nGnRnE attributes.
// Only the pages covering the BAR are mapped, on demand when the BAR is
// acquired; the DTB host-bridge windows bound what may be mapped.
//
// A small reservation ledger gives each live BAR an owner record.  Two BARs
// can share a 4 KiB page (PCI BARs may be smaller than a page), so a page is
// unmapped only when the last reservation covering it goes away.
#include "pci_mmio.hpp"

#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>

#include "page_map_policy.hpp"

namespace astia::arch {
    namespace {
        namespace policy = aarch64::page_map_policy;

        constexpr usz max_pci_mmio_reservations = 128;

        struct window {
            u64  first = 0; // page aligned
            u64  last  = 0; // exclusive, page aligned
            bool used  = false;
        };

        struct reservation {
            u64  first   = 0; // page aligned
            u64  last    = 0; // exclusive, page aligned
            u64  visible = 0; // address the caller uses, inside the first page
            u64  size    = 0; // requested size
            bool used    = false;
        };

        window      windows[aarch64::max_pci_mmio_windows]{};
        u32         window_count = 0;
        reservation reservations[max_pci_mmio_reservations]{};

        // Device-nGnRnE, read/write, never executable.
        constexpr page_flags device_flags = page_flags::present | page_flags::writable |
                                            page_flags::device | page_flags::no_execute;

        constexpr bool add_overflow(u64 first, u64 second) {
            return first > ~u64{0} - second;
        }

        constexpr u64 align_down(u64 value, u64 alignment) {
            return value & ~(alignment - 1);
        }

        constexpr bool align_up(u64 value, u64 alignment, u64& result) {
            const u64 mask = alignment - 1;

            if (value > ~u64{0} - mask)
                return false;

            result = (value + mask) & ~mask;

            return true;
        }

        /// Page span covering [base, base+size).  A BAR may be smaller than a
        /// page and may start inside one, so the span is rounded outwards.
        bool span_of(u64 base, u64 size, u64& first, u64& last) {
            if (size == 0 || add_overflow(base, size))
                return false;

            first = align_down(base, policy::page_size);

            return align_up(base + size, policy::page_size, last) && last > first;
        }

        bool inside_window(u64 first, u64 last) {
            for (const window& item : windows) {
                if (item.used && first >= item.first && last <= item.last)
                    return true;
            }

            return false;
        }

        /// Another live reservation covering `page`, excluding `except`.
        const reservation* covering(u64 page, const reservation* except) {
            for (const reservation& item : reservations) {
                if (!item.used || &item == except)
                    continue;

                if (page >= item.first && page < item.last)
                    return &item;
            }

            return nullptr;
        }
    } // namespace

    namespace aarch64 {
        void set_pci_mmio_windows(const pci_mmio_window* values, u32 count) {
            for (window& item : windows) {
                item = {};
            }

            window_count = 0;

            if (values == nullptr)
                return;

            for (u32 index = 0; index < count && window_count < max_pci_mmio_windows;
                 ++index) {
                u64 first = 0;
                u64 last  = 0;

                if (!span_of(values[index].base, values[index].size, first, last))
                    continue;

                windows[window_count++] = {first, last, true};
            }
        }
    } // namespace aarch64

    bool pci_mmio_map(u64 physical, u64 size, bool, pci_mmio_mapping& mapping) {
        mapping = {};

        u64 first = 0;
        u64 last  = 0;

        if (!span_of(physical, size, first, last) || !inside_window(first, last))
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        reservation* slot = nullptr;

        for (reservation& item : reservations) {
            if (!item.used) {
                slot = &item;

                break;
            }
        }

        if (slot == nullptr)
            return false;

        // Never take over a page that another owner mapped: its attributes
        // and lifetime are not ours to change.  Pages already covered by a
        // live reservation are shared and left untouched.
        for (u64 page = first; page < last; page += policy::page_size) {
            if (covering(page, nullptr) == nullptr &&
                map->translate(page) != page_map::invalid)
                return false;
        }

        u64 mapped = first;

        for (; mapped < last; mapped += policy::page_size) {
            if (covering(mapped, nullptr) != nullptr)
                continue;

            if (!map->map_4k(mapped, mapped, device_flags))
                break;
        }

        if (mapped < last) {
            // Roll back only the pages this call installed.
            for (u64 page = first; page < mapped; page += policy::page_size) {
                if (covering(page, nullptr) == nullptr)
                    (void) map->unmap(page);
            }

            return false;
        }

        *slot = {first, last, physical, size, true};

        // Callers address the BAR by its own start, which may sit inside the
        // first mapped page; only the page-aligned base is mapped.
        mapping = {physical, physical, first, last - first};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        u64 first = 0;
        u64 last  = 0;

        if (!span_of(virtual_address, size, first, last))
            return;

        reservation* slot = nullptr;

        for (reservation& item : reservations) {
            if (item.used && item.visible == virtual_address && item.size == size) {
                slot = &item;

                break;
            }
        }

        // Not ours: leave the page tables alone.
        if (slot == nullptr)
            return;

        *slot = {};

        page_map* map = kernel_page_map();

        if (map == nullptr)
            return;

        for (u64 page = first; page < last; page += policy::page_size) {
            if (covering(page, nullptr) != nullptr)
                continue;

            (void) map->unmap(page);
        }
    }
} // namespace astia::arch
