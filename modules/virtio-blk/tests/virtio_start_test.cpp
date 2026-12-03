#include "virtio_test_support.hpp"

#define ASTIA_TEARDOWN_TEST 1
#include <astia/hw/pci.hpp>

#include "../virtio_blk.cpp"
}

namespace {
    void reset() {
        virtio_test::prepare_device();

        virtio_test::bar_size                  = 0x1000;
        virtio_test::bus_master_enables        = 0;
        virtio_test::bus_master_disables       = 0;
        virtio_test::bar_maps                  = 0;
        virtio_test::bar_unmaps                = 0;
        virtio_test::msix_disables             = 0;
        virtio_test::map_bar_result            = true;
        virtio_test::unmap_bar_result          = true;
        virtio_test::disable_msix_result       = true;
        virtio_test::disable_bus_master_result = true;
        virtio_test::host_dma                  = false;

        virtio_test::reset_release_tracking();
    }

    void assert_released_after_map(astia::hw::pci_device& pci, const controller& value,
                                   unsigned maps) {
        assert(!value.common.mapped());
        assert(!value.notify.mapped());
        assert(!value.device_config.mapped());
        assert(!value.started);
        assert(!value.dma_enabled);
        assert(!value.bars.owned(0));
        assert(!pci.bars[0].mapped_valid);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(virtio_test::bar_maps == maps);
        assert(virtio_test::bar_unmaps == maps);
        assert(virtio_test::bus_master_disables == 1);
    }

    void map_failure_disables_dma() {
        reset();

        virtio_test::map_bar_result = false;

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert(!value.common.mapped());
        assert(!value.started);
        assert(!value.dma_enabled);
        assert(!value._requestqueue.memory);
        assert(!value.bars.owned(0));
        assert(!pci.bars[0].mapped_valid);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(virtio_test::bar_maps == 0);
        assert(virtio_test::bar_unmaps == 0);
        assert(virtio_test::bus_master_disables == 1);
    }

    void short_common_window_releases_bar() {
        reset();

        virtio_test::write_capability(0x40, 0x50, 16, 1, 0, 0x000, 0);

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(virtio_test::msix_disables == 1);
    }

    void region_beyond_bar_releases_bar() {
        reset();

        virtio_test::bar_size = 0x100;

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(virtio_test::msix_disables == 1);
    }

    void feature_negotiation_failure_releases_bar() {
        reset();

        virtio_test::set_features(0);

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(virtio_test::msix_disables == 1);
    }

    void configuration_failure_releases_bar() {
        reset();

        virtio_test::set_capacity(0);

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(virtio_test::msix_disables == 1);
    }

    void queue_setup_failure_releases_bar() {
        reset();

        virtio_test::set_queue_maximum(2);

        virtio_test::host_dma = true;

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(!value._requestqueue.memory);
    }

    void allocation_failure_releases_bar_and_dma() {
        reset();

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_released_after_map(pci, value, 1);
        assert(!value._requestqueue.memory);
    }

    void repeated_failed_probe_teardown_cycles_do_not_accumulate() {
        reset();

        virtio_test::set_features(0);

        astia::hw::pci_device pci{};

        constexpr unsigned cycles = 4;

        for (unsigned cycle = 0; cycle < cycles; ++cycle) {
            controller value{};

            value.pci = &pci;

            assert(!value.start());
            assert(!pci.bars[0].mapped_valid);
            assert(!value.bars.owned(0));

            value.stop();
            value.stop();

            assert(!pci.bars[0].mapped_valid);
            assert(!value.bars.owned(0));
        }

        assert(virtio_test::bar_maps == cycles);
        assert(virtio_test::bar_unmaps == cycles);
        assert(!pci.bars[0].mapped_valid);
    }

    void repeated_successful_probe_teardown_cycles_do_not_accumulate() {
        reset();

        virtio_test::host_dma = true;

        astia::hw::pci_device pci{};

        constexpr unsigned cycles = 3;

        for (unsigned cycle = 0; cycle < cycles; ++cycle) {
            controller value{};

            value.pci = &pci;

            assert(value.start());
            assert(value.started);
            assert(pci.bars[0].mapped_valid);
            assert(value.bars.owned(0));

            value.stop();
            value.stop();

            assert(!pci.bars[0].mapped_valid);
            assert(!value.bars.owned(0));
            assert(!value.started);
            assert(!value._requestqueue.memory);
        }

        assert(virtio_test::bar_maps == cycles);
        assert(virtio_test::bar_unmaps == cycles);
        assert(!pci.bars[0].mapped_valid);
    }

    void teardown_then_reprobe_reacquires_bar() {
        reset();

        virtio_test::host_dma = true;

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(value.start());
        assert(value.started);
        assert(pci.bars[0].mapped_valid);
        assert(value.bars.owned(0));

        value.stop();
        value.stop();

        assert(!pci.bars[0].mapped_valid);
        assert(!value.bars.owned(0));
        assert(!value.started);
        assert(virtio_test::bar_maps == 1);
        assert(virtio_test::bar_unmaps == 1);

        virtio_test::host_dma = false;

        assert(!value.start());
        assert(virtio_test::bar_maps == 2);
        assert(virtio_test::bar_unmaps == 2);
        assert(!pci.bars[0].mapped_valid);
        assert(!value.bars.owned(0));
    }

    void raii_owner_releases_on_scope_exit() {
        reset();

        astia::hw::pci_device pci{};

        {
            pci_mmio_region mapping{};

            assert(!mapping.valid());
            assert(mapping.acquire(pci, 0));
            assert(mapping.valid());
            assert(pci.bars[0].mapped_valid);
            assert(!mapping.acquire(pci, 0));
        }

        assert(!pci.bars[0].mapped_valid);
        assert(virtio_test::bar_maps == 1);
        assert(virtio_test::bar_unmaps == 1);
    }

    void raii_owner_release_is_idempotent() {
        reset();

        astia::hw::pci_device pci{};
        pci_mmio_region       mapping{};

        assert(mapping.acquire(pci, 0));
        assert(mapping.release());
        assert(mapping.release());
        assert(!mapping.valid());
        assert(!pci.bars[0].mapped_valid);
        assert(virtio_test::bar_unmaps == 1);
    }
}

int main() {
    map_failure_disables_dma();
    short_common_window_releases_bar();
    region_beyond_bar_releases_bar();
    feature_negotiation_failure_releases_bar();
    configuration_failure_releases_bar();
    queue_setup_failure_releases_bar();
    allocation_failure_releases_bar_and_dma();
    repeated_failed_probe_teardown_cycles_do_not_accumulate();
    repeated_successful_probe_teardown_cycles_do_not_accumulate();
    teardown_then_reprobe_reacquires_bar();
    raii_owner_releases_on_scope_exit();
    raii_owner_release_is_idempotent();

    return 0;
}
