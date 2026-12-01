// Conformance for the shared PCI BAR owner teardown contract.
//
// Covers the ownership shapes used by rtl8139 (single BAR), nvme (single BAR),
// virtio-blk (several BARs, one owner per BAR), and xHCI (single BAR plus the
// deliberate quarantine detach). It cannot cover a real module load or real
// hardware; the per-driver host tests exercise those drivers directly.

#include <astia/module.hpp>

#include <cassert>

namespace {
    constexpr astia::u8  bar_count  = 4;
    constexpr astia::u64 bar_base   = 0x1'0000'0000ull;
    constexpr astia::u64 bar_length = 0x1000;
    constexpr astia::u64 bar_stride = 0x1000;

    bool     mapped[bar_count]{};
    unsigned map_count      = 0;
    unsigned unmap_count    = 0;
    unsigned unmap_attempts = 0;
    bool     refuse_unmap   = false;

    void reset_fake() {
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

        device.bar_count = bar_count;

        for (astia::u8 index = 0; index < bar_count; ++index) {
            device.bars[index].present = true;
            device.bars[index].size    = bar_length;
        }

        return device;
    }

    bool map_fake(astia::hw::pci_device&, astia::u8 index) {
        if (index >= bar_count || mapped[index])
            return false;

        mapped[index] = true;

        ++map_count;

        return true;
    }

    bool unmap_fake(astia::hw::pci_device&, astia::u8 index) {
        if (index >= bar_count || !mapped[index])
            return false;

        ++unmap_attempts;

        if (refuse_unmap)
            return false;

        mapped[index] = false;

        ++unmap_count;

        return true;
    }

    void assert_balanced() {
        assert(map_count == unmap_count);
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
        return index < bar_count && mapped[index] ? bar_base + index * bar_stride : 0;
    }

    u64 pci_bar_size(const hw::pci_device&, u8 index) {
        return index < bar_count ? bar_length : 0;
    }
} // namespace astia::module

namespace {
    void single_bar_success_teardown() {
        reset_fake();

        astia::hw::pci_device          device = make_device();
        astia::module::pci_mmio_region region;

        assert(region.acquire(device, 0));
        assert(map_count == 1 && unmap_count == 0);
        assert(region.release());
        assert_balanced();
    }

    void single_bar_scope_exit_teardown() {
        reset_fake();

        astia::hw::pci_device device = make_device();

        {
            astia::module::pci_mmio_region region;

            assert(region.acquire(device, 0));
        }

        assert(map_count == 1 && unmap_count == 1);
        assert_balanced();
    }

    void refused_unmap_retry_teardown() {
        reset_fake();

        astia::hw::pci_device          device = make_device();
        astia::module::pci_mmio_region region;

        assert(region.acquire(device, 0));

        refuse_unmap = true;

        assert(!region.release());
        assert(region.valid());
        assert(unmap_attempts == 1);

        refuse_unmap = false;

        assert(region.release());
        assert_balanced();
    }

    void multi_bar_teardown() {
        reset_fake();

        astia::hw::pci_device device = make_device();

        astia::module::pci_mmio_region common;
        astia::module::pci_mmio_region notify;
        astia::module::pci_mmio_region device_config;

        assert(common.acquire(device, 1));
        assert(notify.acquire(device, 2));
        assert(!device_config.acquire(device, 1));
        assert(map_count == 2);

        assert(common.base() == bar_base + bar_stride);
        assert(notify.base() == bar_base + 2 * bar_stride);

        assert(device_config.acquire(device, 3));
        assert(common.release());
        assert(notify.release());
        assert(device_config.release());
        assert_balanced();
    }

    void multi_bar_failure_teardown() {
        reset_fake();

        astia::hw::pci_device device = make_device();

        {
            astia::module::pci_mmio_region common;
            astia::module::pci_mmio_region notify;

            assert(common.acquire(device, 1));
            assert(notify.acquire(device, 2));
        }

        assert(map_count == 2 && unmap_count == 2);
        assert_balanced();
    }

    void with_mapped_bar_failure_teardown() {
        reset_fake();

        astia::hw::pci_device device = make_device();

        assert(!astia::module::with_mapped_bar(
            device, 0, [](astia::module::pci_mmio_region&) { return false; }));

        assert(map_count == 1 && unmap_count == 1);
        assert_balanced();
    }

    void quarantine_detach_keeps_mapping() {
        reset_fake();

        astia::hw::pci_device          device = make_device();
        astia::module::pci_mmio_region region;

        assert(region.acquire(device, 0));

        region.detach_without_release();

        assert(!region.valid());
        assert(map_count == 1 && unmap_count == 0);
        assert(mapped[0]);

        assert(unmap_fake(device, 0));
        assert_balanced();
    }
} // namespace

int main() {
    single_bar_success_teardown();
    single_bar_scope_exit_teardown();
    refused_unmap_retry_teardown();
    multi_bar_teardown();
    multi_bar_failure_teardown();
    with_mapped_bar_failure_teardown();
    quarantine_detach_keeps_mapping();

    return 0;
}
