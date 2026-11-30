#include <astia/module.hpp>

#include "test.hpp"

namespace {
    constexpr astia::u64 bar_base       = 0x1'0000'0000ull;
    constexpr astia::u64 bar_stride     = 0x1000;
    constexpr astia::u64 bar_length     = 0x1000;
    constexpr astia::u8  fake_bar_count = 2;

    bool     mapped[fake_bar_count]{};
    unsigned map_count      = 0;
    unsigned unmap_count    = 0;
    unsigned unmap_attempts = 0;
    bool     refuse_unmap   = false;

    void reset_fixture() {
        for (auto& value : mapped) {
            value = false;
        }

        map_count      = 0;
        unmap_count    = 0;
        unmap_attempts = 0;
        refuse_unmap   = false;
    }

    astia::hw::pci_device make_device() {
        astia::hw::pci_device device{};

        device.bar_count = fake_bar_count;

        for (astia::u8 index = 0; index < fake_bar_count; ++index) {
            device.bars[index].present = true;
            device.bars[index].size    = bar_length;
        }

        return device;
    }

    bool map_fake(astia::hw::pci_device&, astia::u8 index) {
        if (index >= fake_bar_count || mapped[index])
            return false;

        mapped[index] = true;

        ++map_count;

        return true;
    }

    bool unmap_fake(astia::hw::pci_device&, astia::u8 index) {
        if (index >= fake_bar_count || !mapped[index])
            return false;

        ++unmap_attempts;

        if (refuse_unmap)
            return false;

        mapped[index] = false;

        ++unmap_count;

        return true;
    }

    bool returns_to_baseline(unsigned maps, unsigned unmaps) {
        return map_count == maps && unmap_count == unmaps;
    }
} // namespace

namespace astia::module {
    bool pci_map_bar(hw::pci_device& device, u8 index) {
        return map_fake(device, index);
    }

    bool pci_unmap_bar(hw::pci_device& device, u8 index) {
        return unmap_fake(device, index);
    }

    u64 pci_bar_mapped(const hw::pci_device&, u8 index) {
        return index < fake_bar_count && mapped[index] ? bar_base + index * bar_stride
                                                       : 0;
    }

    u64 pci_bar_size(const hw::pci_device&, u8 index) {
        return index < fake_bar_count ? bar_length : 0;
    }
} // namespace astia::module

ASTIA_TEST(pci_mmio_region_acquire_exposes_base_and_length) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region region;

    ASTIA_CHECK(region.acquire(device, 0));
    ASTIA_CHECK(region.valid());
    ASTIA_CHECK(static_cast<bool>(region));
    ASTIA_CHECK(region.base() == bar_base);
    ASTIA_CHECK(region.length() == bar_length);
    ASTIA_CHECK(region.index() == 0);
    ASTIA_CHECK(map_count == 1 && unmap_count == 0);

    ASTIA_CHECK(region.release());
    ASTIA_CHECK(!region.valid() && region.base() == 0 && region.length() == 0);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_release_is_idempotent) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region region;

    ASTIA_CHECK(region.acquire(device, 0));

    const unsigned attempts = unmap_attempts;

    ASTIA_CHECK(region.release());
    ASTIA_CHECK(region.release());
    ASTIA_CHECK(region.release());
    ASTIA_CHECK(unmap_attempts == attempts + 1);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_refused_unmap_retains_ownership) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region region;

    ASTIA_CHECK(region.acquire(device, 1));

    refuse_unmap = true;

    ASTIA_CHECK(!region.release());
    ASTIA_CHECK(region.valid());
    ASTIA_CHECK(region.base() == bar_base + bar_stride);
    ASTIA_CHECK(region.length() == bar_length);
    ASTIA_CHECK(unmap_attempts == 1 && unmap_count == 0);

    refuse_unmap = false;

    ASTIA_CHECK(region.release());
    ASTIA_CHECK(!region.valid());
    ASTIA_CHECK(unmap_attempts == 2 && unmap_count == 1);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_destructor_releases_scope_exit) {
    reset_fixture();

    astia::hw::pci_device device = make_device();

    {
        astia::module::pci_mmio_region region;

        ASTIA_CHECK(region.acquire(device, 0));
        ASTIA_CHECK(map_count == 1 && unmap_count == 0);
    }

    ASTIA_CHECK(unmap_count == 1);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_move_transfers_ownership) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region owner;

    ASTIA_CHECK(owner.acquire(device, 0));

    astia::module::pci_mmio_region moved{
        static_cast<astia::module::pci_mmio_region&&>(owner)};

    // NOLINTBEGIN(clang-analyzer-cplusplus.Move)
    ASTIA_CHECK(!owner.valid());
    ASTIA_CHECK(owner.base() == 0 && owner.length() == 0);
    // NOLINTEND(clang-analyzer-cplusplus.Move)
    ASTIA_CHECK(moved.valid());
    ASTIA_CHECK(moved.base() == bar_base);
    ASTIA_CHECK(unmap_count == 0);

    ASTIA_CHECK(moved.release());
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_move_assignment_releases_previous) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region first;
    astia::module::pci_mmio_region second;

    ASTIA_CHECK(first.acquire(device, 0));
    ASTIA_CHECK(second.acquire(device, 1));

    first = static_cast<astia::module::pci_mmio_region&&>(second);

    ASTIA_CHECK(unmap_count == 1);

    // NOLINTBEGIN(clang-analyzer-cplusplus.Move)
    ASTIA_CHECK(!second.valid());
    // NOLINTEND(clang-analyzer-cplusplus.Move)

    ASTIA_CHECK(first.valid());
    ASTIA_CHECK(first.base() == bar_base + bar_stride);
    ASTIA_CHECK(first.index() == 1);

    ASTIA_CHECK(first.release());
    ASTIA_CHECK(returns_to_baseline(2, 2));
}

ASTIA_TEST(pci_mmio_region_second_acquire_is_refused) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region region;

    ASTIA_CHECK(region.acquire(device, 0));
    ASTIA_CHECK(!region.acquire(device, 1));
    ASTIA_CHECK(map_count == 1);

    ASTIA_CHECK(region.release());
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_moved_from_cannot_be_dereferenced) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region owner;

    ASTIA_CHECK(owner.acquire(device, 0));

    astia::module::pci_mmio_region moved{
        static_cast<astia::module::pci_mmio_region&&>(owner)};

    // NOLINTBEGIN(clang-analyzer-cplusplus.Move)
    ASTIA_CHECK(!owner.valid());
    ASTIA_CHECK(!static_cast<bool>(owner));
    ASTIA_CHECK(owner.base() == 0);
    ASTIA_CHECK(owner.length() == 0);
    ASTIA_CHECK(owner.index() == 0);
    ASTIA_CHECK(owner.release());
    // NOLINTEND(clang-analyzer-cplusplus.Move)
    ASTIA_CHECK(unmap_count == 0);

    ASTIA_CHECK(moved.release());
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_with_mapped_bar_releases_on_success) {
    reset_fixture();

    astia::hw::pci_device device = make_device();

    bool seen = false;

    ASTIA_CHECK(astia::module::with_mapped_bar(
        device, 0, [&](astia::module::pci_mmio_region& region) {
            seen = region.valid() && region.base() == bar_base &&
                   region.length() == bar_length;

            return seen;
        }));

    ASTIA_CHECK(seen);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_with_mapped_bar_releases_on_failure) {
    reset_fixture();

    astia::hw::pci_device device = make_device();

    bool ran = false;

    ASTIA_CHECK(
        !astia::module::with_mapped_bar(device, 0, [&](astia::module::pci_mmio_region&) {
            ran = true;

            return false;
        }));

    ASTIA_CHECK(ran);
    ASTIA_CHECK(returns_to_baseline(1, 1));
}

ASTIA_TEST(pci_mmio_region_detach_keeps_mapping_without_ownership) {
    reset_fixture();

    astia::hw::pci_device          device = make_device();
    astia::module::pci_mmio_region region;

    ASTIA_CHECK(region.acquire(device, 0));

    region.detach_without_release();

    ASTIA_CHECK(!region.valid());
    ASTIA_CHECK(region.base() == 0);
    ASTIA_CHECK(unmap_count == 0 && map_count == 1);

    refuse_unmap = false;

    ASTIA_CHECK(unmap_fake(device, 0));
    ASTIA_CHECK(returns_to_baseline(1, 1));
}
