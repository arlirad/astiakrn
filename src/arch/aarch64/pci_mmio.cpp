// PCI MMIO BAR mapping for the AArch64 identity kernel map.
//
// The kernel map is a single identity-mapped address space (VA == PA), so a
// BAR is mapped at its own physical address.  Non-prefetchable BARs get
// Device-nGnRnE attributes, prefetchable ones Normal Non-cacheable.  Only the
// pages covering the BAR are mapped, on demand when the BAR is acquired; the
// firmware-described host-bridge windows bound what may be mapped.
//
// A reservation ledger gives each live mapping an owner record.  Two BARs can
// share a 4 KiB page (PCI BARs may be smaller than a page), so a page is
// unmapped only when the last reservation covering it goes away.  Hardware
// ECAM pages are often mapped before ACPI asks for them; a mapping whose pages
// are all present outside the BAR windows is accepted as borrowed and never
// torn down by the unmap path.
#include "pci_mmio.hpp"

#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "page_map_policy.hpp"

namespace astia::arch {
    namespace {
        namespace policy = aarch64::page_map_policy;

        struct window {
            u64  first = 0; // page aligned
            u64  last  = 0; // exclusive, page aligned
            bool used  = false;
        };

        struct reservation {
            u64  first      = 0; // page aligned
            u64  last       = 0; // exclusive, page aligned
            u64  visible    = 0; // address the caller uses, inside the first page
            u64  size       = 0; // requested size, the unmap key
            bool owns_pages = false;
            bool used       = false;
        };

        core::spinlock pci_mmio_lock;

        window      windows[aarch64::max_pci_mmio_windows]{};
        reservation reservations[aarch64::max_pci_mmio_reservations]{};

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

        /// Drop one record.  Pages still covered by another record stay
        /// mapped; a borrowed record never touches the page tables.
        void release_reservation(reservation& item) {
            const u64  first      = item.first;
            const u64  last       = item.last;
            const bool owns_pages = item.owns_pages;

            item = {};

            if (!owns_pages)
                return;

            page_map* map = kernel_page_map();
            if (map == nullptr)
                return;

            for (u64 page = first; page < last; page += policy::page_size) {
                if (covering(page, nullptr) == nullptr)
                    (void) map->unmap(page);
            }
        }

        /// Caller holds pci_mmio_lock.
        void reset_reservations() {
            for (reservation& item : reservations) {
                if (item.used)
                    release_reservation(item);
            }
        }
    } // namespace

    namespace aarch64 {
        void set_pci_mmio_windows(const astia::arch::pci_mmio_window* values, u32 count) {
            astia::arch::interrupt_spinlock_guard guard(pci_mmio_lock);

            reset_reservations();

            for (window& item : windows) {
                item = {};
            }

            if (values == nullptr)
                return;

            u32 stored = 0;

            for (u32 index = 0; index < count && stored < max_pci_mmio_windows; ++index) {
                u64 first = 0;
                u64 last  = 0;

                if (!span_of(values[index].base, values[index].size, first, last))
                    continue;

                windows[stored++] = {first, last, true};
            }
        }
    } // namespace aarch64

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        mapping = {};

        u64 first = 0;
        u64 last  = 0;

        if (!span_of(physical, size, first, last))
            return false;

        page_map* map = kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        astia::arch::interrupt_spinlock_guard guard(pci_mmio_lock);

        // One owner per key: a second map would be torn down by the first
        // unmap even though the caller still uses it.
        for (const reservation& item : reservations) {
            if (item.used && item.visible == physical && item.size == size)
                return false;
        }

        reservation* slot = nullptr;

        for (reservation& item : reservations) {
            if (!item.used) {
                slot = &item;

                break;
            }
        }

        if (slot == nullptr)
            return false;

        const bool inside = inside_window(first, last);

        // Outside the BAR windows only a range that is already mapped and not
        // owned by this ledger is allowed: borrow it (ACPI ECAM) and never
        // remap or tear it down.
        if (!inside) {
            for (u64 page = first; page < last; page += policy::page_size) {
                if (covering(page, nullptr) != nullptr ||
                    map->translate(page) == page_map::invalid)
                    return false;
            }

            *slot = {first, last, physical, size, false, true};

            mapping = {physical, physical, first, size};

            return true;
        }

        // Inside a BAR window, never take over a page that another owner
        // mapped: its attributes and lifetime are not ours to change.
        for (u64 page = first; page < last; page += policy::page_size) {
            if (covering(page, nullptr) == nullptr &&
                map->translate(page) != page_map::invalid)
                return false;
        }

        const page_flags flags = prefetchable ? aarch64::pci_mmio_prefetchable_flags
                                              : aarch64::pci_mmio_device_flags;

        u64 mapped = first;

        for (; mapped < last; mapped += policy::page_size) {
            if (covering(mapped, nullptr) != nullptr)
                continue;

            if (!map->map_4k(mapped, mapped, flags))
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

        *slot = {first, last, physical, size, true, true};

        // Callers address the BAR by its own start, which may sit inside the
        // first mapped page; only the page-aligned base is mapped.
        mapping = {physical, physical, first, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        u64 first = 0;
        u64 last  = 0;

        if (!span_of(virtual_address, size, first, last))
            return;

        astia::arch::interrupt_spinlock_guard guard(pci_mmio_lock);

        for (reservation& item : reservations) {
            if (item.used && item.visible == virtual_address && item.size == size) {
                release_reservation(item);

                return;
            }
        }
    }
} // namespace astia::arch
