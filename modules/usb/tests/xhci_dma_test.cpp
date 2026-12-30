#include "xhci_test_support.hpp"

#define ASTIA_USB_TEST_MMIO xhci_test::test_mmio
#include <astia/hw/pci.hpp>

#include "../xhci.cpp"

#include <cassert>

namespace astia::core::name {
    bool allocate(category, u8, char* buffer, usz capacity) {
        if (buffer == nullptr || capacity < 6)
            return false;

        buffer[0] = 'r';
        buffer[1] = 'n';
        buffer[2] = 'd';
        buffer[3] = 'i';
        buffer[4] = 's';
        buffer[5] = '0';

        if (capacity > 6)
            buffer[6] = '\0';

        return true;
    }
} // namespace astia::core::name

namespace astia::net {
    void netdev::dispatch_rx(packet_view) {}

    core::task<bool> bus::bind(netdev&) {
        co_return false;
    }

    core::task<void> bus::unbind(netdev&) {
        co_return error_t::enone;
    }
} // namespace astia::net

using namespace astia::usb::xhci;

namespace {
    astia::hw::pci_device make_device() {
        astia::hw::pci_device device{};

        device.class_code            = 0x0c;
        device.subclass              = 0x03;
        device.programming_interface = 0x30;
        device.bar_count             = 1;
        device.bars[0].present       = true;

        return device;
    }

    void prepare(bool address_64) {
        xhci_test::reset_allocator();
        xhci_test::reset_bar(address_64);
    }

    void assert_low_allocations() {
        assert(xhci_test::allocation_count == 9);

        for (unsigned i = 0; i < xhci_test::allocation_count; ++i) {
            const astia::u64 physical = xhci_test::allocation_physical[i];
            const astia::u64 size = xhci_test::allocation_pages[i] * astia::mm::page_size;

            assert(physical < xhci_test::dma_32bit_limit);
            assert(physical + size <= xhci_test::dma_32bit_limit);
        }
    }

    void assert_high_allocations() {
        assert(xhci_test::allocation_count == 9);

        for (unsigned i = 0; i < xhci_test::allocation_count; ++i) {
            const astia::u64 physical = xhci_test::allocation_physical[i];
            const astia::u64 size = xhci_test::allocation_pages[i] * astia::mm::page_size;

            assert(physical >= xhci_test::dma_32bit_limit);
            assert(physical + size > xhci_test::dma_32bit_limit);
        }
    }

    void assert_low_programming() {
        const astia::u64 dcbaap = xhci_test::load64(xhci_test::cap_length + 0x30);
        const astia::u64 crcr   = xhci_test::load64(xhci_test::cap_length + 0x18);
        const astia::u64 erstba = xhci_test::load64(xhci_test::runtime_base + 0x10);
        const astia::u64 erdp   = xhci_test::load64(xhci_test::runtime_base + 0x18);

        assert(dcbaap != 0 && dcbaap < xhci_test::dma_32bit_limit);
        assert((crcr & ~astia::u64{1}) < xhci_test::dma_32bit_limit);
        assert(erstba != 0 && erstba < xhci_test::dma_32bit_limit);
        assert(erdp != 0 && erdp < xhci_test::dma_32bit_limit);
    }

    void assert_high_programming() {
        const astia::u64 dcbaap = xhci_test::load64(xhci_test::cap_length + 0x30);
        const astia::u64 crcr   = xhci_test::load64(xhci_test::cap_length + 0x18);
        const astia::u64 erstba = xhci_test::load64(xhci_test::runtime_base + 0x10);
        const astia::u64 erdp   = xhci_test::load64(xhci_test::runtime_base + 0x18);

        assert(dcbaap >= xhci_test::dma_32bit_limit);
        assert((crcr & ~astia::u64{1}) >= xhci_test::dma_32bit_limit);
        assert(erstba >= xhci_test::dma_32bit_limit);
        assert(erdp >= xhci_test::dma_32bit_limit);
    }

    void test_probe_reads_address_64() {
        prepare(false);

        probe_result result{};

        assert(probe(xhci_test::bar, xhci_test::bar_size, result));
        assert(result.valid);
        assert(!result.capabilities.address_64);

        prepare(true);

        assert(probe(xhci_test::bar, xhci_test::bar_size, result));
        assert(result.valid);
        assert(result.capabilities.address_64);
    }

    void test_ac64_clear_uses_low_dma() {
        prepare(false);

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) == 0);
        assert_low_allocations();
        assert_low_programming();
        assert(xhci_test::dma_programming_writes != 0);
        assert(value.stop());
    }

    void test_ac64_clear_high_only_fails_without_programming() {
        prepare(false);

        xhci_test::low_memory_available = false;

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) != 0);
        assert(xhci_test::allocation_count == 0);
        assert(xhci_test::dma_programming_writes == 0);
        assert(!device.bars[0].mapped_valid);
        assert(!device.bus_master_enabled);
        assert(xhci_test::unmap_count == 1);
        assert(xhci_test::bus_master_disables == 1);
    }

    void test_ac64_set_keeps_unlimited_dma() {
        prepare(true);

        xhci_test::next_high_physical = xhci_test::dma_32bit_limit;

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) == 0);
        assert_high_allocations();
        assert_high_programming();
        assert(xhci_test::dma_programming_writes != 0);
        assert(value.stop());
    }

    void test_shared_irq_attaches_and_releases() {
        prepare(false);

        xhci_test::irq_available = true;

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) == 0);
        assert(xhci_test::irq_attach_calls == 1);
        assert(xhci_test::irq_listener != nullptr);
        assert((xhci_test::load32(xhci_test::cap_length) & (1u << 2)) != 0);

        xhci_test::test_irq.deliver();

        assert(value.stop());
        assert(xhci_test::irq_detach_calls == 1);
        assert(xhci_test::irq_listener == nullptr);
    }

    void test_polled_irq_still_delivers_events() {
        prepare(false);

        xhci_test::irq_available = true;
        xhci_test::irq_polled    = true;

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) == 0);
        assert(xhci_test::irq_attach_calls == 1);
        assert((xhci_test::load32(xhci_test::cap_length) & (1u << 2)) == 0);

        trb transfer{};

        transfer.control = trb_type_bits(trb_type::transfer_event) | trb_cycle;

        trb port_change{};

        port_change.control =
            trb_type_bits(trb_type::port_status_change_event) | trb_cycle;

        value.test_inject_event(0, transfer);
        value.test_inject_event(1, port_change);

        xhci_test::test_irq.deliver();

        assert(value.test_port_change_pending());
        assert(value.test_event_dequeue() == 2);
        assert((xhci_test::load32(xhci_test::cap_length) & (1u << 2)) == 0);

        assert(value.stop());
        assert(xhci_test::irq_detach_calls == 1);
    }

    void test_irq_event_ring_path() {
        prepare(false);

        astia::hw::pci_device device = make_device();
        controller            value{};

        assert(value.start(&device) == 0);

        trb transfer{};

        transfer.control = trb_type_bits(trb_type::transfer_event) | trb_cycle;

        trb port_change{};

        port_change.control =
            trb_type_bits(trb_type::port_status_change_event) | trb_cycle;

        value.test_inject_event(0, transfer);
        value.test_inject_event(1, port_change);

        value.test_start_irq();
        value.test_deliver_irq();

        // The handler consumes the port status change event and keeps only
        // the notification; the transfer event stays queued for its owner.
        assert(value.test_port_change_pending());
        assert(value.test_event_dequeue() == 2);
        assert((value.test_erdp() & (astia::u64{1} << 3)) != 0);

        trb event{};

        assert(value.test_take_event(event));
        assert(((event.control.get() >> 10) & 0x3fu) ==
               static_cast<unsigned>(trb_type::transfer_event));
        assert(!value.test_take_event(event));

        assert(value.stop());
    }
} // namespace

int main() {
    xhci_test::install_di_context();

    test_probe_reads_address_64();
    test_ac64_clear_uses_low_dma();
    test_ac64_clear_high_only_fails_without_programming();
    test_ac64_set_keeps_unlimited_dma();
    test_shared_irq_attaches_and_releases();
    test_polled_irq_still_delivers_events();
    test_irq_event_ring_path();

    return 0;
}
