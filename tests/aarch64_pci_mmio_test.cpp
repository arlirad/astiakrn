#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>

#include "pci_mmio.hpp"
#include "test.hpp"

namespace {
    using astia::arch::page_flags;
    using astia::arch::page_map;
    namespace aarch64 = astia::arch::aarch64;

    constexpr astia::u64 low_window_base  = 0x10000000ULL;
    constexpr astia::u64 low_window_size  = 0x2eff0000ULL;
    constexpr astia::u64 high_window_base = 0x8000000000ULL;
    constexpr astia::u64 high_window_size = 0x8000000000ULL;

    void publish_virt_windows() {
        const aarch64::pci_mmio_window windows[] = {
            {low_window_base, low_window_size},
            {high_window_base, high_window_size},
        };

        aarch64::set_pci_mmio_windows(windows, 2);
    }

    page_map* kernel_map() {
        page_map* map = astia::arch::kernel_page_map();

        if (!map->valid())
            *map = page_map::create();

        return map;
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
    ASTIA_CHECK(mapping.size == 0x1000);
    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);
    ASTIA_CHECK(map->writable(low_window_base));
    ASTIA_CHECK(!map->executable(low_window_base));

    astia::arch::pci_mmio_unmap(mapping.virtual_address, 0x100);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_shares_a_page_between_bars) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping first{};
    astia::arch::pci_mmio_mapping second{};

    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base + 0x200, 0x100, false, first));
    ASTIA_CHECK(astia::arch::pci_mmio_map(low_window_base + 0x300, 0x100, false, second));

    ASTIA_CHECK(first.mapped_base == second.mapped_base);

    astia::arch::pci_mmio_unmap(first.virtual_address, 0x100);

    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);

    astia::arch::pci_mmio_unmap(second.virtual_address, 0x100);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_rounds_span_outwards) {
    publish_virt_windows();

    page_map* map = kernel_map();

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(
        astia::arch::pci_mmio_map(low_window_base + 0xf00, 0x200, false, mapping));
    ASTIA_CHECK(mapping.mapped_base == low_window_base);
    ASTIA_CHECK(mapping.size == 0x2000);
    ASTIA_CHECK(map->translate(low_window_base) == low_window_base);
    ASTIA_CHECK(map->translate(low_window_base + 0x1000) == low_window_base + 0x1000);

    astia::arch::pci_mmio_unmap(mapping.virtual_address, 0x200);

    ASTIA_CHECK(map->translate(low_window_base) == page_map::invalid);
    ASTIA_CHECK(map->translate(low_window_base + 0x1000) == page_map::invalid);
}

ASTIA_TEST(aarch64_pci_mmio_refuses_outside_windows) {
    publish_virt_windows();

    astia::arch::pci_mmio_mapping mapping{};

    // RAM, zero, and a window crossing the boundary are all refused.
    ASTIA_CHECK(!astia::arch::pci_mmio_map(0x40000000ULL, 0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(0, 0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(low_window_base + low_window_size - 0x800,
                                           0x1000, false, mapping));
    ASTIA_CHECK(!astia::arch::pci_mmio_map(low_window_base, 0, false, mapping));
    ASTIA_CHECK(mapping.virtual_address == 0);
}

ASTIA_TEST(aarch64_pci_mmio_refuses_to_take_over_a_live_mapping) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = low_window_base + 0x400000;

    ASTIA_CHECK(map->map_4k(address, address, rw));

    astia::arch::pci_mmio_mapping mapping{};

    ASTIA_CHECK(!astia::arch::pci_mmio_map(address, 0x1000, false, mapping));
    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}

ASTIA_TEST(aarch64_pci_mmio_unknown_unmap_leaves_the_page) {
    publish_virt_windows();

    page_map* map = kernel_map();

    constexpr astia::u64 address = low_window_base + 0x800000;

    ASTIA_CHECK(map->map_4k(address, address, rw));

    astia::arch::pci_mmio_unmap(address, 0x1000);

    ASTIA_CHECK(map->translate(address) == address);

    (void) map->unmap(address);
}
