#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>

#include "page_map_policy.hpp"
#include "pci_mmio.hpp"
#include "test.hpp"

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;
    namespace aarch64 = astia::arch::aarch64;
    namespace policy  = astia::arch::aarch64::page_map_policy;

    constexpr astia::u64 low_window_base  = 0x10000000ULL;
    constexpr astia::u64 low_window_size  = 0x2eff0000ULL;
    constexpr astia::u64 high_window_base = 0x8000000000ULL;
    constexpr astia::u64 high_window_size = 0x8000000000ULL;

    page_map* kernel_map() {
        page_map* map = astia::arch::kernel_page_map();

        if (!map->valid())
            *map = page_map::create();

        return map;
    }

    /// Also resets the mapper's reservation ledger between cases.
    void publish_virt_windows() {
        const astia::arch::pci_mmio_window windows[] = {
            {low_window_base, low_window_size},
            {high_window_base, high_window_size},
        };

        aarch64::set_pci_mmio_windows(windows, 2);
    }

    void publish_window(astia::u64 base, astia::u64 size) {
        const astia::arch::pci_mmio_window window{base, size};

        aarch64::set_pci_mmio_windows(&window, 1);
    }

    astia::u64 attr_index(astia::u64 bits) {
        return (bits >> 2) & 0x7;
    }

    constexpr page_flags rw = page_flags::present | page_flags::writable;
} // namespace

ASTIA_TEST(aarch64_pci_mmio_refuses_without_windows) {
    aarch64::set_pci_mmio_windows(nullptr, 0);

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(low_window_base, 0x100, false, mapping));
    ASTIA_CHECK(mapping.virtual_address == 0);
    ASTIA_CHECK(mapping.mapped_base == 0);
}

ASTIA_TEST(aarch64_pci_mmio_maps_sub_page_bar_and_unmaps) {
    publish_virt_windows();

    page_map* map = kernel_map();

    ASTIA_CHECK(map->valid());

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(
        astia::arch::pci_mmio_map(low_window_base + 0x100, 0x100, false, mapping));
    ASTIA_CHECK(mapping.physical == low_window_base + 0x100);
    ASTIA_CHECK(mapping.virtual_address == low_window_base + 0x100);
    ASTIA_CHECK(mapping.mapped_base == low_window_base);
    ASTIA_CHECK(mapping.size == 0x100);
    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);
    ASTIA_CHECK(map->writable(low_window_base));
    ASTIA_CHECK(!map->executable(low_window_base));

    astia::arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_accepts_the_lower_window_edge) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base, 0x100, false, mapping));
    ASTIA_CHECK(mapping.mapped_base == low_window_base);

    astia::arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);

    // One page below the window is outside it.
    astia::arch::pci_mmio_mapping outside{};

    ASTIA_CHECK(
        !astia::arch::pci_mmio_map(low_window_base - 0x100, 0x100, false, outside));
    ASTIA_CHECK(outside.virtual_address == 0);
}

ASTIA_TEST(aarch64_pci_mmio_shares_a_page_between_bars) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping first{};
    astia::arch::pci_mmio_mapping second{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base + 0x200, 0x100, false, first));
    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base + 0x300, 0x100, false, second));

    ASTIA_CHECK(first.mapped_base == second.mapped_base);

    astia::arch::pci_mmio_unmap(first.virtual_address, first.size);

    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);

    astia::arch::pci_mmio_unmap(second.virtual_address, second.size);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_rejects_a_duplicate_key) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping first{};
    astia::arch::pci_mmio_mapping second{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base + 0x500, 0x100, false, first));
    ASTIA_CHECK(
        !astia::arch::pci_mmio_map(low_window_base + 0x500, 0x100, false, second));

    astia::arch::pci_mmio_unmap(first.virtual_address, first.size);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_overlapping_spans_keep_shared_pages) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 base = low_window_base + 0x1000;

    astia::arch::pci_mmio_mapping first{};
    astia::arch::pci_mmio_mapping second{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(base, 0x1000, false, first));
    ASTIA_CHECK(astia::arch::pci_mmio_map(base + 0x800, 0x1000, false, second));

    astia::arch::pci_mmio_unmap(first.virtual_address, first.size);

    ASTIA_CHECK(map->translate(base) == base);
    ASTIA_CHECK(map->translate(base + 0x1000) == base + 0x1000);

    astia::arch::pci_mmio_unmap(second.virtual_address, second.size);

    ASTIA_CHECK(map->translate(base) == page_map::invalid);
    ASTIA_CHECK(map->translate(base + 0x1000) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_rounds_span_outwards_and_keys_on_request) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(
        astia::arch::pci_mmio_map(low_window_base + 0xf00, 0x200, false, mapping));
    ASTIA_CHECK(mapping.mapped_base == low_window_base);
    // The unmap key is the requested size, not the page-rounded span.
    ASTIA_CHECK(mapping.size == 0x200);
    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);
    ASTIA_CHECK(map->translate(low_window_base + 0x1000) == low_window_base + 0x1000);

    astia::arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
    ASTIA_CHECK(map->translate(low_window_base + 0x1000) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_refuses_outside_windows) {
    publish_virt_windows();

    astia::arch::pci_mmio_mapping mapping{};

    // RAM, zero, a window-crossing request, and an empty request.
    ASTIA_CHECK(!astia::arch::pci_mmio_map(0x40000000ULL, 0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(0, 0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(low_window_base + low_window_size - 0x800,
                                           0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(low_window_base, 0, false, mapping));
    ASTIA_CHECK(mapping.virtual_address == 0);
}

ASTIA_TEST(aarch64_pci_mmio_rolls_back_a_partial_failure) {
    // First page fits the 48-bit VA range, the second does not: the base page
    // mapping fails.
    // after the first page was installed.
    constexpr astia::u64 edge = (1ULL << 48) - 0x1000;

    publish_window(edge, 0x3000);

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(edge, 0x2000, false, mapping));
    ASTIA_CHECK(mapping.virtual_address == 0);
    ASTIA_CHECK(map->translate(edge) == page_map::invalid);
    ASTIA_CHECK(map->translate(edge + 0x1000) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_refuses_to_take_over_a_live_mapping) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = low_window_base + 0x400000;

    ASTIA_CHECK(map->map(address, address, 1, rw));

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(address, 0x1000, false, mapping));
    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}

ASTIA_TEST(aarch64_pci_mmio_borrows_an_already_mapped_range) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = 0x50000000ULL;

    // Outside the BAR windows, as an ECAM page is after early boot.
    ASTIA_CHECK(map->map(address, address, 1, rw));

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(address, 0x1000, false, mapping));
    ASTIA_CHECK(mapping.virtual_address == address);

    astia::arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);

    // Borrowed: the unmap must not tear the pre-existing mapping down.
    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}

ASTIA_TEST(aarch64_pci_mmio_refuses_a_partially_mapped_outside_range) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = 0x51000000ULL;

    ASTIA_CHECK(map->map(address, address, 1, rw));

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(address, 0x2000, false, mapping));
    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}

ASTIA_TEST(aarch64_pci_mmio_exhausts_the_ledger) {
    publish_virt_windows();

    constexpr astia::u64 base = low_window_base + 0x200000;

    for (astia::u32 index = 0; index < aarch64::max_pci_mmio_reservations; ++index) {
        astia::arch::pci_mmio_mapping mapping{};

        ASTIA_CHECK(
            astia::arch::pci_mmio_map(base + index * 0x1000, 0x1000, false, mapping));
    }

    astia::arch::pci_mmio_mapping overflow{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(
        base + aarch64::max_pci_mmio_reservations * 0x1000, 0x1000, false, overflow));

    for (astia::u32 index = 0; index < aarch64::max_pci_mmio_reservations; ++index) {
        astia::arch::pci_mmio_unmap(base + index * 0x1000, 0x1000);
    }
}

ASTIA_TEST(aarch64_pci_mmio_unknown_unmap_leaves_the_page) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = low_window_base + 0x800000;

    ASTIA_CHECK(map->map(address, address, 1, rw));

    astia::arch::pci_mmio_unmap(address, 0x1000);

    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}

ASTIA_TEST(aarch64_pci_mmio_repository_reset_releases_owned_pages) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(
        astia::arch::pci_mmio_map(low_window_base + 0x600, 0x100, false, mapping));
    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);

    // Re-publishing the windows resets the ledger between cases.
    publish_virt_windows();

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_uses_device_memory_attributes) {
    publish_virt_windows();

    constexpr astia::u64 device_attributes =
        policy::leaf_attributes(aarch64::pci_mmio_device_flags, true);

    ASTIA_CHECK(attr_index(device_attributes) == 0);
    ASTIA_CHECK((device_attributes & policy::descriptor_pxn) != 0);
    ASTIA_CHECK((device_attributes & policy::descriptor_uxn) != 0);
    ASTIA_CHECK((device_attributes & policy::descriptor_ap_ro) == 0);

    constexpr astia::u64 prefetchable_attributes =
        policy::leaf_attributes(aarch64::pci_mmio_prefetchable_flags, true);

    ASTIA_CHECK(attr_index(prefetchable_attributes) == 2);

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(
        astia::arch::pci_mmio_map(low_window_base + 0x700, 0x100, false, mapping));
    ASTIA_CHECK(map->writable(low_window_base));
    ASTIA_CHECK(!map->executable(low_window_base));

    astia::arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);
}
