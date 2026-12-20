#include <astia/acpi.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/netdev.hpp>

#include "../rtl8139_protocol.hpp"

#include <cassert>

namespace {
    unsigned   bar_maps            = 0;
    unsigned   bar_unmaps          = 0;
    unsigned   bus_master_enables  = 0;
    unsigned   bus_master_disables = 0;
    unsigned   dma_allocations     = 0;
    unsigned   dma_releases        = 0;
    bool       map_bar_result      = true;
    bool       unmap_bar_result    = true;
    bool       host_dma            = false;
    bool       dma_high_physical   = false;
    bool       reset_succeeds      = true;
    astia::u64 bar_size            = 0x1000;

    alignas(astia::mm::page_size) unsigned char bar_memory[0x1000]{};
    alignas(astia::mm::page_size) unsigned char dma_memory[16384]{};

    void reset_fake() {
        bar_maps            = 0;
        bar_unmaps          = 0;
        bus_master_enables  = 0;
        bus_master_disables = 0;
        dma_allocations     = 0;
        dma_releases        = 0;
        map_bar_result      = true;
        unmap_bar_result    = true;
        host_dma            = true;
        dma_high_physical   = false;
        reset_succeeds      = true;
        bar_size            = 0x1000;

        for (auto& byte : bar_memory) {
            byte = 0;
        }
    }

    void make_device(astia::hw::pci_device& device) {
        device                       = astia::hw::pci_device{};
        device.vendor_id             = astia::rtl8139::pci_vendor_id;
        device.device_id             = astia::rtl8139::pci_device_id;
        device.class_code            = astia::rtl8139::pci_class_network;
        device.subclass              = astia::rtl8139::pci_subclass_ethernet;
        device.programming_interface = astia::rtl8139::pci_programming_interface;
        device.bar_count             = 1;
        device.bars[0].present       = true;
        device.bars[0].io            = false;
    }
}

namespace astia::mm {
    dma_buffer::dma_buffer(dma_buffer&&) noexcept {}

    dma_buffer& dma_buffer::operator=(dma_buffer&&) noexcept {
        return *this;
    }

    dma_buffer::~dma_buffer() {
        release();
    }

    bool dma_buffer::allocate(usz pages, bool zero, u64) {
        if (!host_dma || pages == 0)
            return false;

        if (zero) {
            for (usz i = 0; i < pages * astia::mm::page_size; ++i) {
                dma_memory[i] = 0;
            }
        }

        _physical = dma_high_physical ? UINT64_MAX : 0x100000;
        _address  = dma_memory;
        _pages    = pages;

        ++dma_allocations;

        return true;
    }

    void dma_buffer::abandon() {
        _address  = nullptr;
        _physical = 0;
        _pages    = 0;
    }

    void dma_buffer::release() {
        if (_address == nullptr)
            return;

        _address  = nullptr;
        _physical = 0;
        _pages    = 0;

        ++dma_releases;
    }

    void dma_buffer::swap(dma_buffer&) noexcept {}
}

namespace astia::acpi {
    u64 rsdp() {
        return 0;
    }

    u64 ioapic_base() {
        return 0;
    }

    u8 gsi_for_irq(u8 irq) {
        return irq;
    }

    bool resolve_pci_route(u8, u8, u8, u8, pci_route&) {
        return false;
    }
}

namespace astia::arch {
    bool register_irq_handler(u8, irq_handler, irq_callback_enter, irq_callback_leave,
                              void*) {
        return false;
    }

    bool route_gsi(u8, u64, u8) {
        return false;
    }

    bool unmask_irq_handler(u8) {
        return false;
    }

    bool unregister_irq_handler(u8) {
        return true;
    }

    bool mask_irq_handler(u8) {
        return true;
    }

    u32 timer_hz() {
        return 1000;
    }

    void cpu::nointerrupts() {}

    void cpu::interrupts() {}

    void cpu::relax() noexcept {}

    bool cpu::check_interrupts() {
        return false;
    }
}

namespace astia::core::detail {
    bool disarm_timer(void*) {
        return true;
    }

    bool arm_timer_callback(void*, void (*)(void*), u64) {
        return false;
    }

    bool quiesce_timer(void*) {
        return true;
    }
}

namespace astia::hw {
    pci_msix_route::~pci_msix_route() {}

    pci_msix_route& pci_msix_route::operator=(pci_msix_route&&) noexcept {
        return *this;
    }

    bool pci_enable_bus_master(pci_device& device) {
        device.command |= 1u << 2;
        device.bus_master_enabled = true;

        ++bus_master_enables;

        return true;
    }

    bool pci_disable_bus_master(pci_device& device) {
        ++bus_master_disables;

        device.command &= ~(1u << 2);
        device.bus_master_enabled = false;

        return true;
    }

    bool pci_dma_map(u64 physical, u64 size, u64& bus_address) {
        bus_address = physical;

        return size != 0;
    }

    void pci_dma_unmap(u64, u64) {}

    bool pci_map_bar(pci_device& device, u8 index) {
        if (!map_bar_result || device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = true;

        ++bar_maps;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        ++bar_unmaps;

        if (!unmap_bar_result)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    u64 pci_bar_mapped(const pci_device& device, u8 index) {
        return device.bars[index].mapped_valid ? reinterpret_cast<u64>(bar_memory) : 0;
    }

    u64 pci_bar_size(const pci_device&, u8) {
        return bar_size;
    }

    u16 pci_read16(const pci_device&, u16) {
        return 0;
    }

    bool pci_write16(pci_device&, u16, u16) {
        return true;
    }

    bool pci_msix_request(pci_device*, arch::interrupt_vector_handler, void*,
                          pci_msix_route*) {
        return false;
    }

    bool pci_msix_program(pci_msix_route*) {
        return false;
    }

    bool pci_msix_enable(pci_msix_route*) {
        return false;
    }

    bool pci_msix_unmask(pci_msix_route*) {
        return false;
    }

    bool pci_msix_disable(pci_msix_route*) {
        return true;
    }

    bool pci_msix_release(pci_msix_route*) {
        return true;
    }
} // namespace astia::hw

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail

namespace astia::net {
    void netdev::dispatch_rx(packet_view) {}
}

#define ASTIA_RTL8139_START_TEST 1
#include "../rtl8139.cpp"

namespace {} // namespace

struct rtl8139_test_access {
    static bool reset() {
        return reset_succeeds;
    }

    static void install_reset_hook() {
        rtl8139::_reset_hook = &rtl8139_test_access::reset;
    }

    static bool bar_owned(const rtl8139& value) {
        return value._bar.valid();
    }

    static bool dma_owned(const rtl8139& value) {
        return static_cast<bool>(value._rx_ring_dma);
    }

    static astia::rtl8139::device_state state(const rtl8139& value) {
        return value.state();
    }

    static int probe(rtl8139& value, astia::hw::pci_device& device) {
        return value.attach(&device);
    }
};

namespace {
    void install_reset_hook() {
        rtl8139_test_access::install_reset_hook();
    }

    void successful_attach_and_detach_release_everything() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        assert(rtl8139_test_access::probe(value, device) == 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::probed_no_irq);
        assert(rtl8139_test_access::bar_owned(value));
        assert(rtl8139_test_access::dma_owned(value));
        assert(device.bars[0].mapped_valid);
        assert(device.bus_master_enabled);
        assert(bar_maps == 1);
        assert(bar_unmaps == 0);

        assert(value.detach_process() == 0);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!rtl8139_test_access::dma_owned(value));
        assert(!device.bars[0].mapped_valid);
        assert(!device.bus_master_enabled);
        assert((device.command & (1u << 2)) == 0);
        assert(bar_unmaps == 1);
        assert(dma_releases == 1);

        const unsigned maps     = bar_maps;
        const unsigned unmaps   = bar_unmaps;
        const unsigned releases = dma_releases;

        assert(value.detach_process() == 0);
        assert(value.detach_process() == 0);
        assert(bar_maps == maps);
        assert(bar_unmaps == unmaps);
        assert(dma_releases == releases);
    }

    void attach_reads_the_mac_from_idr() {
        reset_fake();

        const astia::u8 expected[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

        for (astia::usz index = 0; index < 6; ++index) {
            bar_memory[index] = expected[index];
        }

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        assert(rtl8139_test_access::probe(value, device) == 0);

        const auto& mac = value.address();

        assert(mac.length == 6);

        for (astia::usz index = 0; index < 6; ++index) {
            assert(mac.bytes[index] == expected[index]);
        }

        assert(value.detach_process() == 0);
    }

    void repeated_probe_teardown_does_not_accumulate() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        constexpr unsigned cycles = 4;

        for (unsigned cycle = 0; cycle < cycles; ++cycle) {
            assert(rtl8139_test_access::probe(value, device) == 0);
            assert(device.bars[0].mapped_valid);
            assert(rtl8139_test_access::bar_owned(value));

            assert(value.detach_process() == 0);
            assert(value.detach_process() == 0);
            assert(!device.bars[0].mapped_valid);
            assert(!rtl8139_test_access::bar_owned(value));
            assert(!rtl8139_test_access::dma_owned(value));
        }

        assert(bar_maps == cycles);
        assert(bar_unmaps == cycles);
        assert(dma_allocations == cycles);
        assert(dma_releases == cycles);
        assert(!device.bars[0].mapped_valid);
    }

    void teardown_then_reacquire_succeeds() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        assert(rtl8139_test_access::probe(value, device) == 0);
        assert(value.detach_process() == 0);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);

        host_dma = false;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 2);
        assert(bar_unmaps == 2);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));

        host_dma = true;

        assert(rtl8139_test_access::probe(value, device) == 0);
        assert(bar_maps == 3);
        assert(bar_unmaps == 2);
        assert(device.bars[0].mapped_valid);
        assert(rtl8139_test_access::bar_owned(value));

        assert(value.detach_process() == 0);
        assert(bar_unmaps == 3);
        assert(!device.bars[0].mapped_valid);
    }

    void map_failure_leaves_no_dma_or_mapping() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        map_bar_result = false;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 0);
        assert(bar_unmaps == 0);
        assert(dma_allocations == 0);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!rtl8139_test_access::dma_owned(value));
        assert(!device.bus_master_enabled);
        assert(bus_master_disables == 1);
    }

    void short_bar_releases_after_map() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        bar_size = 0x80;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);
        assert(dma_allocations == 0);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!device.bus_master_enabled);
        assert(bus_master_disables == 1);
    }

    void dma_allocation_failure_releases_bar() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        host_dma = false;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);
        assert(dma_allocations == 0);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!rtl8139_test_access::dma_owned(value));
        assert(!device.bus_master_enabled);
    }

    void reset_failure_releases_bar_and_dma() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        reset_succeeds = false;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);
        assert(dma_allocations == 1);
        assert(dma_releases == 1);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!rtl8139_test_access::dma_owned(value));
        assert(!device.bus_master_enabled);
    }

    void configure_failure_releases_bar_and_dma() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        dma_high_physical = true;

        assert(rtl8139_test_access::probe(value, device) != 0);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);
        assert(dma_allocations == 1);
        assert(dma_releases == 1);
        assert(!device.bars[0].mapped_valid);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!rtl8139_test_access::dma_owned(value));
        assert(!device.bus_master_enabled);
    }

    void refused_unmap_retains_ownership_for_retry() {
        reset_fake();

        astia::hw::pci_device device{};
        rtl8139               value{};

        make_device(device);
        install_reset_hook();

        assert(rtl8139_test_access::probe(value, device) == 0);
        assert(bus_master_enables == 1);

        unmap_bar_result = false;

        assert(value.detach_process() != 0);
        assert(rtl8139_test_access::bar_owned(value));
        assert(device.bars[0].mapped_valid);
        assert(bar_unmaps == 1);

        unmap_bar_result = true;

        assert(value.detach_process() == 0);
        assert(!rtl8139_test_access::bar_owned(value));
        assert(!device.bars[0].mapped_valid);
        assert(bar_unmaps == 2);
        assert(dma_releases == 1);
        assert(rtl8139_test_access::state(value) ==
               astia::rtl8139::device_state::detached);
    }

    void mapping_raii_releases_on_scope_exit_and_is_idempotent() {
        reset_fake();

        astia::hw::pci_device device{};

        make_device(device);

        {
            pci_mmio_region mapping{};

            assert(!mapping.valid());
            assert(mapping.acquire(device, 0));
            assert(mapping.valid());
            assert(device.bars[0].mapped_valid);
            assert(!mapping.acquire(device, 0));
        }

        assert(!device.bars[0].mapped_valid);
        assert(bar_maps == 1);
        assert(bar_unmaps == 1);

        pci_mmio_region mapping{};

        assert(mapping.acquire(device, 0));
        assert(mapping.release());
        assert(mapping.release());
        assert(!mapping.valid());
        assert(!device.bars[0].mapped_valid);
        assert(bar_unmaps == 2);
    }
}

int main() {
    successful_attach_and_detach_release_everything();
    attach_reads_the_mac_from_idr();
    repeated_probe_teardown_does_not_accumulate();
    teardown_then_reacquire_succeeds();
    map_failure_leaves_no_dma_or_mapping();
    short_bar_releases_after_map();
    dma_allocation_failure_releases_bar();
    reset_failure_releases_bar_and_dma();
    configure_failure_releases_bar_and_dma();
    refused_unmap_retains_ownership_for_retry();
    mapping_raii_releases_on_scope_exit_and_is_idempotent();

    return 0;
}
