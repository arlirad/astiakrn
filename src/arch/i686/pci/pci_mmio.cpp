#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>

// M1 PCI MMIO policy for i686: identity (the direct map is flat), with the
// BAR pages mapped uncached on demand through the kernel page map.  The
// reservation table is a fixed-capacity stand-in for the ownership ledger the
// x86_64 port keeps in pci_mmio_owner.cpp; M3 replaces it.

namespace astia::arch {
    namespace {
        struct reservation {
            u64 physical        = 0;
            u64 bytes           = 0;
            u64 virtual_address = 0;
        };

        constexpr usz max_reservations = 16;

        reservation reservations[max_reservations]{};
        usz         reservation_count = 0;

        constexpr u64 page_mask = 0xFFFull;
        constexpr u64 page_size = 0x1000ull;

        u64 page_base(u64 value) {
            return value & ~page_mask;
        }

        u64 page_limit(u64 value) {
            return (value + page_size - 1) & ~page_mask;
        }
    } // namespace

    bool write_combining_supported() {
        // IA32_PAT is programmed with WC in the x86_64 port; the 32-bit port
        // does not own PAT yet.
        return false;
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        page_map* map = kernel_page_map();

        if (map == nullptr || mapped_bytes == 0)
            return mmio_conflict_status::absent;

        for (u64 offset = 0; offset < mapped_bytes; offset += page_size) {
            if (map->translate(base + offset) != page_map::invalid)
                return mmio_conflict_status::direct_mapped;
        }

        return mmio_conflict_status::absent;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || (base & page_mask) != 0)
            return mmio_reserve_result::invalid;

        if (reservation_count == max_reservations)
            return mmio_reserve_result::full;

        reservations[reservation_count++] = {base, mapped_bytes, virtual_address};

        return mmio_reserve_result::ok;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (usz index = 0; index < reservation_count; ++index) {
            if (reservations[index].virtual_address != virtual_address ||
                reservations[index].bytes != mapped_bytes)
                continue;

            reservations[index] = reservations[--reservation_count];

            return true;
        }

        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        (void) prefetchable;

        page_map* map = kernel_page_map();

        if (map == nullptr || size == 0)
            return false;

        const u64 first = page_base(physical);
        const u64 last  = page_limit(physical + size);

        if (last < first)
            return false;

        for (u64 address = first; address < last; address += page_size) {
            if (map->translate(address) != page_map::invalid)
                continue;

            if (!map->map_4k(address, address, mmio_device_page_flags()))
                return false;
        }

        mapping.physical        = physical;
        mapping.virtual_address = physical;
        mapping.mapped_base     = first;
        mapping.size            = last - first;

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        // Identity mappings may be shared with another BAR or the firmware
        // map; M1 leaves them installed.  The ownership ledger lands with the
        // PCI driver milestone.
        (void) virtual_address;
        (void) size;
    }
} // namespace astia::arch
