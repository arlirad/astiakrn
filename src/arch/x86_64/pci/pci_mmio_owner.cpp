#include "pci_mmio_owner.hpp"

#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>

namespace astia::arch::x86_64 {
    namespace {
        using logs = astia::log::context<"arch">::child<"pci">;
        u64                pci_mmio_alias_floor = pci_identity_window_size;
        pci_mmio_va_limits pci_mmio_limits{};

        enum class mmio_reservation_owner : u8 {
            pci,
            generic,
        };

        struct mmio_reservation {
            u64                    first           = 0;
            u64                    last            = 0;
            u64                    mapped_base     = 0;
            u64                    virtual_address = 0;
            u64                    size            = 0;
            mmio_reservation_owner owner           = mmio_reservation_owner::pci;
            bool                   used            = false;
        };

        // A BAR above the direct map is mapped in the arch high window; the
        // physical address is not encodable in a page-table entry beyond
        // MAXPHYADDR (x86_64: 52 bits).
        constexpr u64 max_physical_address = (u64{1} << 52) - 1;

        core::spinlock   mmio_reservation_lock;
        mmio_reservation mmio_reservations[pci_mmio_owner_capacity]{};

        mmio_reservation* find_mmio_reservation(u64 virtual_address, u64 size) {
            for (auto& item : mmio_reservations) {
                if (item.used && item.virtual_address == virtual_address &&
                    item.size == size)
                    return &item;
            }

            return nullptr;
        }

        mmio_reservation* free_mmio_reservation() {
            for (auto& item : mmio_reservations) {
                if (!item.used)
                    return &item;
            }

            return nullptr;
        }

        /// Page extent a live reservation occupies in the virtual window.
        u64 reserved_bytes(const mmio_reservation& item) {
            return item.last - item.first + mm::page_size;
        }

        /// Lowest free page-aligned range of `bytes` in the high BAR window.
        /// Live reservations are kept in no particular order, so the scan
        /// restarts at the end of every blocker; capacity bounds the loop.
        u64 allocate_high_va(u64 bytes) {
            const mmio_window_bounds window = pci_high_window();

            if (window.base == 0 || window.limit <= window.base || bytes == 0 ||
                bytes > window.limit - window.base)
                return 0;

            u64 cursor = align_up(window.base, static_cast<u64>(mm::page_size));

            if (bytes > window.limit - cursor)
                return 0;

            for (unsigned attempt = 0; attempt <= pci_mmio_owner_capacity; ++attempt) {
                u64 blocker     = 0;
                u64 blocker_end = 0;

                for (const auto& item : mmio_reservations) {
                    if (!item.used || item.mapped_base == 0)
                        continue;

                    const u64 start = item.mapped_base;
                    const u64 end   = start + reserved_bytes(item);

                    if (end <= cursor || start >= cursor + bytes)
                        continue;

                    if (blocker == 0 || start < blocker) {
                        blocker     = start;
                        blocker_end = end;
                    }
                }

                if (blocker == 0)
                    return cursor;

                cursor = align_up(blocker_end, static_cast<u64>(mm::page_size));

                if (bytes > window.limit - cursor)
                    return 0;
            }

            return 0;
        }
    } // namespace

    void pci_mmio_owner_configure(u64 alias_floor, pci_mmio_va_limits limits) {
        core::spinlock_guard guard(mmio_reservation_lock);

        for (auto& item : mmio_reservations) {
            item = {};
        }

        pci_mmio_alias_floor = alias_floor;
        pci_mmio_limits      = limits;
    }

    bool pci_mmio_owner_map(u64 physical, u64 size, bool prefetchable,
                            pci_mmio_mapping& mapping) {
        mapping = {};

        core::spinlock_guard guard(mmio_reservation_lock);

        const pci_mmio_range range =
            pci_mmio_range_check(physical, size, pci_mmio_alias_floor);

        if (range == pci_mmio_range::invalid) {
            logs::error("PCI BAR refused: invalid range phys=%llx size=%llx", physical,
                        size);

            return false;
        }

        if (range == pci_mmio_range::write_back_alias) {
            logs::error("PCI BAR refused: phys=%llx size=%llx page=%llx "
                        "overlaps write-back alias below %llx",
                        physical, size, physical & ~static_cast<u64>(mm::page_mask),
                        pci_mmio_alias_floor);

            return false;
        }

        const pci_mmio_page_span span = pci_mmio_page_span_of(physical, size);

        const bool direct =
            pci_mmio_range_fits_direct_map(span.first, span.last, pci_mmio_limits);

        u64 mapped_base = 0;

        if (direct) {
            mapped_base = pci_mmio_limits.kernel_base + span.first;
        }
        else {
            // Above the direct map: a 64-bit BAR can live anywhere below
            // MAXPHYADDR, so place it in the high virtual window instead of
            // refusing the device.
            if (span.last > max_physical_address) {
                logs::error("PCI BAR refused: phys=%llx size=%llx "
                            "page=%llx-%llx exceeds MAXPHYADDR",
                            physical, size, span.first, span.last);

                return false;
            }

            mapped_base = allocate_high_va(span.last - span.first + mm::page_size);
            if (mapped_base == 0) {
                logs::error("PCI BAR refused: phys=%llx size=%llx "
                            "no space left in the high MMIO window",
                            physical, size);

                return false;
            }
        }

        auto* map = kernel_page_map();
        if (map == nullptr)
            return false;

        for (const auto& item : mmio_reservations) {
            if (!item.used)
                continue;

            if (pci_mmio_spans_overlap(span, {item.first, item.last})) {
                logs::error("PCI BAR refused: phys=%llx size=%llx "
                            "page=%llx-%llx overlaps active MMIO reservation "
                            "va=%llx size=%llx",
                            physical, size, span.first, span.last, item.virtual_address,
                            item.size);

                return false;
            }
        }

        mmio_reservation* slot = free_mmio_reservation();
        if (slot == nullptr) {
            logs::error("PCI BAR refused: mapping table full phys=%llx size=%llx",
                        physical, size);

            return false;
        }

        for (u64 page = span.first, virt = mapped_base;;
             page += mm::page_size, virt += mm::page_size) {
            if (map->translate(virt) != page_map::invalid) {
                logs::error("PCI BAR refused: phys=%llx size=%llx "
                            "target=%llx already mapped",
                            physical, size, virt);

                return false;
            }

            if (page == span.last)
                break;
        }

        const page_flags flags = pci_bar_page_flags(prefetchable);

        for (u64 page = span.first, virt = mapped_base;;
             page += mm::page_size, virt += mm::page_size) {
            if (!map->map_4k(virt, page, flags)) {
                for (u64 rollback = mapped_base; rollback < virt;
                     rollback += mm::page_size) {
                    map->unmap(rollback);
                }

                return false;
            }

            if (page == span.last)
                break;
        }

        // Callers address the BAR by its own start, which may sit inside the
        // first page; only the page-aligned base is mapped.
        const u64 visible = mapped_base + (physical - span.first);

        *slot = {span.first, span.last, mapped_base,
                 visible,    size,      mmio_reservation_owner::pci,
                 true};

        mapping.physical        = physical;
        mapping.virtual_address = visible;
        mapping.mapped_base     = mapped_base;
        mapping.size            = size;

        if (!direct)
            logs::info("PCI BAR high mapping: phys=%llx size=%llx va=%llx", physical,
                       size, visible);

        return true;
    }

    void pci_mmio_owner_unmap(u64 virtual_address, u64 size) {
        core::spinlock_guard guard(mmio_reservation_lock);

        mmio_reservation* mapping = find_mmio_reservation(virtual_address, size);

        if (mapping == nullptr || mapping->owner != mmio_reservation_owner::pci) {
            logs::error("PCI unmap refused: no mapping va=%llx size=%llx",
                        virtual_address, size);

            return;
        }

        auto* map = kernel_page_map();
        if (map == nullptr) {
            logs::error("PCI unmap refused: no page map va=%llx size=%llx",
                        virtual_address, size);

            return;
        }

        for (u64 offset = 0; offset <= mapping->last - mapping->first;
             offset += mm::page_size) {
            map->unmap(mapping->mapped_base + offset);
        }

        *mapping = {};
    }

    mmio_borrow_status pci_mmio_owner_borrow_status(u64 base, u64 mapped_bytes) {
        core::spinlock_guard guard(mmio_reservation_lock);

        if (mapped_bytes == 0 || (base & mm::page_mask) != 0 ||
            (mapped_bytes & mm::page_mask) != 0 || base > ~u64{0} - (mapped_bytes - 1))
            return mmio_borrow_status::out_of_range;

        const pci_mmio_page_span span = pci_mmio_page_span_of(base, mapped_bytes);

        if (!pci_mmio_range_fits_direct_map(span.first, span.last, pci_mmio_limits))
            return mmio_borrow_status::out_of_range;

        for (const auto& item : mmio_reservations) {
            if (!item.used || !pci_mmio_spans_overlap(span, {item.first, item.last}))
                continue;

            return item.owner == mmio_reservation_owner::pci
                       ? mmio_borrow_status::pci_owned
                       : mmio_borrow_status::generic_owned;
        }

        auto* map = kernel_page_map();
        if (map == nullptr)
            return mmio_borrow_status::absent;

        bool all_direct = true;
        bool aliased    = false;

        for (u64 page = span.first;; page += mm::page_size) {
            const bool identity = map->translate(page) == page;
            if (identity)
                aliased = true;

            if (map->translate(kernel_base + page) == page)
                aliased = true;
            else
                all_direct = false;

            if (page == span.last)
                break;
        }

        if (all_direct)
            return mmio_borrow_status::borrowable;

        return mmio_borrow_status_for(false, false, false, aliased);
    }

    mmio_reserve_result pci_mmio_owner_reserve_generic(u64 base, u64 mapped_bytes,
                                                       u64 virtual_address) {
        core::spinlock_guard guard(mmio_reservation_lock);

        if (mapped_bytes == 0 || (base & mm::page_mask) != 0 ||
            (mapped_bytes & mm::page_mask) != 0 || base > ~u64{0} - (mapped_bytes - 1))
            return mmio_reserve_result::invalid;

        const pci_mmio_page_span span = pci_mmio_page_span_of(base, mapped_bytes);

        for (const auto& item : mmio_reservations) {
            if (item.used && pci_mmio_spans_overlap(span, {item.first, item.last}))
                return mmio_reserve_result::busy;
        }

        mmio_reservation* slot = free_mmio_reservation();
        if (slot == nullptr)
            return mmio_reserve_result::full;

        *slot = {span.first,
                 span.last,
                 virtual_address & ~static_cast<u64>(mm::page_mask),
                 virtual_address,
                 mapped_bytes,
                 mmio_reservation_owner::generic,
                 true};

        return mmio_reserve_result::ok;
    }

    bool pci_mmio_owner_release_generic(u64 virtual_address, u64 mapped_bytes) {
        core::spinlock_guard guard(mmio_reservation_lock);

        mmio_reservation* mapping = find_mmio_reservation(virtual_address, mapped_bytes);

        if (mapping == nullptr || mapping->owner != mmio_reservation_owner::generic) {
            logs::error("generic MMIO release refused: no reservation va=%llx size=%llx",
                        virtual_address, mapped_bytes);

            return false;
        }

        *mapping = {};

        return true;
    }
} // namespace astia::arch::x86_64
