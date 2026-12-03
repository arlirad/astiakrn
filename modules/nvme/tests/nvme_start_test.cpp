#include "nvme_test_support.hpp"

#define ASTIA_TEARDOWN_TEST 1
#include <astia/hw/pci.hpp>

#include "../nvme.cpp"
}

namespace {
    void reset() {
        nvme_test::bar_mapped                = 0;
        nvme_test::bar_size                  = register_space;
        nvme_test::bus_master_enables        = 0;
        nvme_test::bus_master_disables       = 0;
        nvme_test::bar_maps                  = 0;
        nvme_test::bar_unmaps                = 0;
        nvme_test::msix_disables             = 0;
        nvme_test::map_bar_result            = true;
        nvme_test::unmap_bar_result          = true;
        nvme_test::disable_msix_result       = true;
        nvme_test::disable_bus_master_result = true;
        nvme_test::before_disable_check      = nullptr;
        nvme_test::host_dma                  = false;

        nvme_test::reset_release_tracking();
    }

    void assert_rejected_after_bar_map(astia::hw::pci_device& pci,
                                       const controller&      value) {
        assert(value.registers == nullptr);
        assert(!value.started);
        assert(!value.dma_enabled);
        assert(!pci.bars[0].mapped_valid);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(nvme_test::bar_maps == 1);
        assert(nvme_test::bar_unmaps == 1);
        assert(nvme_test::bus_master_disables == 1);
        assert(nvme_test::msix_disables == 0);
    }

    void assert_rejected_after_msix_disable(astia::hw::pci_device& pci,
                                            const controller&      value) {
        assert(value.registers == nullptr);
        assert(!value.started);
        assert(!value.dma_enabled);
        assert(!pci.bars[0].mapped_valid);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(nvme_test::bar_maps == 1);
        assert(nvme_test::bar_unmaps == 1);
        assert(nvme_test::bus_master_disables == 1);
        assert(nvme_test::msix_disables == 1);
    }

    void map_failure_disables_dma() {
        reset();

        nvme_test::map_bar_result = false;

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert(value.registers == nullptr);
        assert(!value.started);
        assert(!value.dma_enabled);
        assert(!pci.bars[0].mapped_valid);
        assert(!pci.bus_master_enabled);
        assert((pci.command & (1u << 2)) == 0);
        assert(nvme_test::bar_maps == 0);
        assert(nvme_test::bar_unmaps == 0);
        assert(nvme_test::bus_master_disables == 1);
    }

    void invalid_mapped_window_releases_bar() {
        reset();

        astia::hw::pci_device pci{};
        controller            value{};

        value.pci = &pci;

        assert(!value.start());
        assert_rejected_after_bar_map(pci, value);
    }

    void missing_bar_size_releases_bar() {
        reset();

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::bar_size = 0;
        value.pci           = &pci;

        assert(!value.start());
        assert_rejected_after_bar_map(pci, value);
    }

    void short_bar_releases_bar() {
        reset();

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::bar_mapped = 0x100000;
        nvme_test::bar_size   = register_space - 1;
        value.pci             = &pci;

        assert(!value.start());
        assert_rejected_after_bar_map(pci, value);
    }

    void capability_failure_releases_bar() {
        reset();

        alignas(8) unsigned char registers[register_space]{};

        registers[6] = 1;

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::bar_mapped = reinterpret_cast<astia::u64>(registers);
        value.pci             = &pci;

        assert(!value.start());
        assert_rejected_after_msix_disable(pci, value);
    }

    void allocation_failure_releases_bar() {
        reset();

        alignas(8) unsigned char registers[register_space]{};

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::bar_mapped = reinterpret_cast<astia::u64>(registers);
        value.pci             = &pci;

        assert(!value.start());
        assert_rejected_after_msix_disable(pci, value);
    }

    void queue_enable_failure_releases_bar_and_dma() {
        reset();

        alignas(8) unsigned char registers[register_space]{};

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::host_dma   = true;
        nvme_test::bar_mapped = reinterpret_cast<astia::u64>(registers);
        value.pci             = &pci;

        assert(!value.start());
        assert_rejected_after_msix_disable(pci, value);
        assert(!value.admin_sq);
        assert(!value.admin_cq);
        assert(!value.io_sq);
        assert(!value.io_cq);
        assert(!value.identify_page);
    }

    void repeated_probe_teardown_cycles_do_not_accumulate() {
        reset();

        alignas(8) unsigned char registers[register_space]{};

        astia::hw::pci_device pci{};

        nvme_test::bar_mapped = reinterpret_cast<astia::u64>(registers);

        constexpr unsigned cycles = 4;

        for (unsigned cycle = 0; cycle < cycles; ++cycle) {
            controller value{};

            value.pci = &pci;

            assert(!value.start());
            assert(!pci.bars[0].mapped_valid);
            assert(!value.bar.valid());

            value.stop();
            value.stop();

            assert(!pci.bars[0].mapped_valid);
            assert(!value.bar.valid());
        }

        assert(nvme_test::bar_maps == cycles);
        assert(nvme_test::bar_unmaps == cycles);
        assert(!pci.bars[0].mapped_valid);
    }

    void teardown_then_reprobe_reacquires_bar() {
        reset();

        alignas(8) unsigned char registers[register_space]{};

        astia::hw::pci_device pci{};
        controller            value{};

        nvme_test::host_dma   = true;
        nvme_test::bar_mapped = reinterpret_cast<astia::u64>(registers);

        value.pci = &pci;

        assert(value.bar.acquire(pci, 0));
        assert(value.bar.valid());
        assert(pci.bars[0].mapped_valid);

        value.registers   = registers;
        value.started     = true;
        value.dma_enabled = true;

        pci.command            = 1u << 2;
        pci.bus_master_enabled = true;

        assert(value.admin_sq.allocate());
        assert(value.admin_cq.allocate());

        value.stop();
        value.stop();

        assert(!pci.bars[0].mapped_valid);
        assert(!value.bar.valid());
        assert(value.registers == nullptr);
        assert(!value.started);
        assert(nvme_test::bar_maps == 1);
        assert(nvme_test::bar_unmaps == 1);

        nvme_test::host_dma = false;

        assert(!value.start());
        assert(nvme_test::bar_maps == 2);
        assert(nvme_test::bar_unmaps == 2);
        assert(!pci.bars[0].mapped_valid);
        assert(!value.bar.valid());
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
        assert(nvme_test::bar_maps == 1);
        assert(nvme_test::bar_unmaps == 1);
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
        assert(nvme_test::bar_unmaps == 1);
    }
}

int main() {
    map_failure_disables_dma();
    invalid_mapped_window_releases_bar();
    missing_bar_size_releases_bar();
    short_bar_releases_bar();
    capability_failure_releases_bar();
    allocation_failure_releases_bar();
    queue_enable_failure_releases_bar_and_dma();
    repeated_probe_teardown_cycles_do_not_accumulate();
    teardown_then_reprobe_reacquires_bar();
    raii_owner_releases_on_scope_exit();
    raii_owner_release_is_idempotent();

    return 0;
}
