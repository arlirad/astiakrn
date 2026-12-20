#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>

// MMIO on MIPS is reached through KSEG1, the fixed uncached segment: physical
// `p` is at 0xffffffffa0000000 + p for the first 512 MiB.  No page-table entry
// is needed, so the "window" is KSEG1 and reservations only arbitrate who owns
// which extent.

namespace astia::arch {
    namespace {
        constexpr u64 kseg1_base     = 0xffffffffa0000000ull;
        constexpr u64 kseg1_window   = 0x20000000ull;
        constexpr u64 physical_limit = 1ull << 36; // PABITS of the QEMU target.

        struct reservation {
            u64  virtual_address = 0;
            u64  size            = 0;
            bool used            = false;
        };

        constexpr usz max_reservations = 32;
        reservation   reservations[max_reservations]{};

        bool overlaps(u64 base, u64 bytes, u64 other_base, u64 other_bytes) {
            return base < other_base + other_bytes && other_base < base + bytes;
        }

        bool page_aligned(u64 value) {
            return (value & 0xfffull) == 0;
        }
    } // namespace

    mmio_window_bounds mmio_window() {
        return {kseg1_base, kseg1_base + kseg1_window};
    }

    mmio_window_bounds pci_high_window() {
        // KSEG1 already reaches every PCI BAR in this machine.
        return {0, 0};
    }

    mmio_conflict_status mmio_conflict_status_of(u64 base, u64 mapped_bytes) {
        if (mapped_bytes == 0)
            return mmio_conflict_status::absent;

        if (base >= physical_limit || mapped_bytes > physical_limit - base)
            return mmio_conflict_status::out_of_range;

        for (const reservation& entry : reservations) {
            if (entry.used && overlaps(base, mapped_bytes,
                                       entry.virtual_address - kseg1_base, entry.size))
                return mmio_conflict_status::generic_owned;
        }

        if (base + mapped_bytes <= direct_map_limit)
            return mmio_conflict_status::direct_mapped;

        return mmio_conflict_status::absent;
    }

    mmio_reserve_result mmio_reserve_generic(u64 base, u64 mapped_bytes,
                                             u64 virtual_address) {
        if (mapped_bytes == 0 || !page_aligned(base) || !page_aligned(mapped_bytes))
            return mmio_reserve_result::invalid;

        if (virtual_address < kseg1_base || mapped_bytes > kseg1_window ||
            virtual_address - kseg1_base > kseg1_window - mapped_bytes)
            return mmio_reserve_result::invalid;

        for (const reservation& entry : reservations) {
            if (entry.used && overlaps(virtual_address, mapped_bytes,
                                       entry.virtual_address, entry.size))
                return mmio_reserve_result::busy;
        }

        for (reservation& entry : reservations) {
            if (!entry.used) {
                entry = {virtual_address, mapped_bytes, true};

                return mmio_reserve_result::ok;
            }
        }

        return mmio_reserve_result::full;
    }

    bool mmio_release_generic(u64 virtual_address, u64 mapped_bytes) {
        for (reservation& entry : reservations) {
            if (entry.used && entry.virtual_address == virtual_address &&
                entry.size == mapped_bytes) {
                entry.used = false;

                return true;
            }
        }

        return false;
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        (void) prefetchable;

        if (size == 0 || !page_aligned(physical) || physical >= kseg1_window)
            return false;

        // Reservations are page-granular; a BAR may be smaller than a page
        // (the rtl8139's is 256 bytes), so reserve its containing pages while
        // the mapping keeps the true extent.
        const u64 reserved = (size + 0xfffull) & ~u64{0xfffull};

        if (reserved > kseg1_window - physical)
            return false;

        const u64 virtual_address = kseg1_base + physical;

        if (mmio_reserve_generic(physical, reserved, virtual_address) !=
            mmio_reserve_result::ok)
            return false;

        mapping = {physical, virtual_address, physical, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        (void) mmio_release_generic(virtual_address, (size + 0xfffull) & ~u64{0xfffull});
    }
} // namespace astia::arch
