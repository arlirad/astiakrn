#include <astia/arch/interrupts.hpp>
#include <astia/arch/timer.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/netdev.hpp>

#include "../e1000e_protocol.hpp"

#include <cassert>

namespace {
    constexpr astia::u32 fake_register_bytes = 0x20000;

    unsigned   bar_maps            = 0;
    unsigned   bar_unmaps          = 0;
    unsigned   bus_master_enables  = 0;
    unsigned   bus_master_disables = 0;
    unsigned   dma_allocations     = 0;
    unsigned   dma_releases        = 0;
    unsigned   dispatched_rx       = 0;
    bool       map_bar_result      = true;
    bool       unmap_bar_result    = true;
    astia::u64 bar_size            = fake_register_bytes;
    astia::usz dma_cursor          = 0;

    alignas(astia::mm::page_size) unsigned char bar_memory[fake_register_bytes]{};
    alignas(astia::mm::page_size) unsigned char dma_memory[1 << 20]{};

    void reset_fake() {
        bar_maps            = 0;
        bar_unmaps          = 0;
        bus_master_enables  = 0;
        bus_master_disables = 0;
        dma_allocations     = 0;
        dma_releases        = 0;
        dispatched_rx       = 0;
        map_bar_result      = true;
        unmap_bar_result    = true;
        bar_size            = fake_register_bytes;
        dma_cursor          = 0;

        for (auto& byte : bar_memory) {
            byte = 0;
        }

        for (auto& byte : dma_memory) {
            byte = 0;
        }
    }

    void make_device(astia::hw::pci_device& device) {
        device            = astia::hw::pci_device{};
        device.vendor_id  = astia::e1000e::pci_vendor_id;
        device.device_id  = astia::e1000e::pci_device_82574l;
        device.class_code = astia::e1000e::pci_class_network;
        device.subclass   = astia::e1000e::pci_subclass_ethernet;
        device.bar_count  = 6;
        device.bars[astia::e1000e::register_bar].present = true;
        device.bars[astia::e1000e::register_bar].io      = false;
    }

    /// MAC 52:54:00:12:34:56 in the receive address registers.
    void make_registers() {
        const astia::u32 mac_low  = 0x12005452u;
        const astia::u32 mac_high = 0x5634u;

        for (unsigned index = 0; index < 4; ++index) {
            bar_memory[0x5400 + index] =
                static_cast<unsigned char>(mac_low >> (index * 8));
        }

        bar_memory[0x5404] = static_cast<unsigned char>(mac_high);
        bar_memory[0x5405] = static_cast<unsigned char>(mac_high >> 8);
    }
} // namespace

namespace astia::mm {
    dma_buffer::dma_buffer(dma_buffer&&) noexcept {}

    dma_buffer& dma_buffer::operator=(dma_buffer&&) noexcept {
        return *this;
    }

    dma_buffer::~dma_buffer() {
        release();
    }

    bool dma_buffer::allocate(usz pages, bool zero, u64) {
        if (pages == 0 || dma_cursor + pages * astia::mm::page_size > sizeof(dma_memory))
            return false;

        if (zero) {
            for (usz i = 0; i < pages * astia::mm::page_size; ++i) {
                dma_memory[dma_cursor + i] = 0;
            }
        }

        _physical = 0x100000 + dma_cursor;
        _address  = dma_memory + dma_cursor;
        _pages    = pages;
        dma_cursor += pages * astia::mm::page_size;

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
} // namespace astia::mm

namespace astia::arch {
    void cpu::nointerrupts() {}

    void cpu::interrupts() {}

    void cpu::relax() noexcept {}

    bool cpu::check_interrupts() {
        return false;
    }

    u32 timer_hz() {
        return 1000;
    }

    u64 timer_ns() {
        static u64 now = 0;

        now += 1000000000ull;

        return now;
    }
} // namespace astia::arch

namespace astia::hw {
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

    bool pci_config_read16(pci_bdf, u16, u16& value) {
        value = 0xffffu;

        return false;
    }

    bool pci_config_write16(pci_bdf, u16, u16) {
        return false;
    }
} // namespace astia::hw

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
} // namespace astia::log::detail

namespace astia::net {
    void netdev::dispatch_rx(packet_view) {
        ++dispatched_rx;
    }
} // namespace astia::net

#include "../e1000e.cpp"

struct e1000e_test_access {
    static bool reset() {
        return true;
    }

    static void install_reset_hook() {
        e1000e::_reset_hook = &e1000e_test_access::reset;
    }

    static int probe(e1000e& value, astia::hw::pci_device& device) {
        return value.probe(&device);
    }

    static int detach(e1000e& value) {
        return value.detach_process();
    }

    static astia::e1000e::device_state state(const e1000e& value) {
        return value.state();
    }

    static bool bar_owned(const e1000e& value) {
        return value._bar.valid();
    }

    static bool dma_owned(const e1000e& value) {
        return static_cast<bool>(value._descriptor_dma) &&
               static_cast<bool>(value._rx_dma);
    }

    static astia::e1000e::rx_descriptor* rx_descriptors(e1000e& value) {
        return value.rx_descriptors();
    }

    static astia::u8* rx_buffer(e1000e& value, astia::u32 index) {
        return value.rx_buffer(index);
    }

    static void irq(e1000e& value) {
        value.irq();
    }

    static astia::u32 rx_packets(const e1000e& value) {
        return value._rx_packets;
    }

    static astia::u32 rx_dropped(const e1000e& value) {
        return value._rx_dropped;
    }

    static astia::u32 rx_cursor(const e1000e& value) {
        return value._rx_cursor;
    }

    static void set_rx_cursor(e1000e& value, astia::u32 cursor) {
        value._rx_cursor = cursor;
    }
};

namespace {
    void successful_probe_and_detach_release_everything() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);
        e1000e_test_access::install_reset_hook();

        assert(e1000e_test_access::probe(value, device) == 0);
        assert(e1000e_test_access::state(value) ==
               astia::e1000e::device_state::probed_no_irq);
        assert(e1000e_test_access::bar_owned(value));
        assert(e1000e_test_access::dma_owned(value));
        assert(bar_maps == 1);
        assert(bus_master_enables == 1);
        assert(dma_allocations == 2);

        // The MAC from IDR reached the netdev.
        assert(value.address().bytes[0] == 0x52);
        assert(value.address().bytes[1] == 0x54);
        assert(value.address().bytes[2] == 0x00);
        assert(value.address().bytes[3] == 0x12);
        assert(value.address().bytes[4] == 0x34);
        assert(value.address().bytes[5] == 0x56);

        assert(e1000e_test_access::detach(value) == 0);
        assert(e1000e_test_access::state(value) == astia::e1000e::device_state::detached);
        assert(!e1000e_test_access::bar_owned(value));
        assert(!e1000e_test_access::dma_owned(value));
        assert(bar_unmaps == 1);
        assert(bus_master_disables == 1);
        assert(dma_releases == 2);
    }

    void wrong_pci_identity_is_rejected() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);

        device.vendor_id = 0x1234;

        assert(e1000e_test_access::probe(value, device) != 0);
        assert(bar_maps == 0);
        assert(dma_allocations == 0);
    }

    void missing_register_bar_is_rejected() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);

        device.bars[astia::e1000e::register_bar].present = false;

        assert(e1000e_test_access::probe(value, device) != 0);
        assert(bar_maps == 0);
    }

    void rx_descriptor_dispatch_drains_the_ring() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);
        assert(e1000e_test_access::probe(value, device) == 0);

        auto*      rx    = e1000e_test_access::rx_descriptors(value);
        astia::u8* frame = e1000e_test_access::rx_buffer(value, 0);

        for (unsigned index = 0; index < 60; ++index) {
            frame[index] = static_cast<astia::u8>(index);
        }

        // Hand the first descriptor back the way the chip does: descriptor
        // done and the frame length (with FCS).
        asm volatile("" ::: "memory");

        rx[0].length = 64;
        rx[0].status = astia::e1000e::rx_status_descriptor_done;

        e1000e_test_access::irq(value);

        assert(dispatched_rx == 1);
        assert(e1000e_test_access::rx_packets(value) == 1);

        // The driver re-armed the descriptor for the chip.
        asm volatile("" ::: "memory");
        assert(rx[0].status == 0);
    }

    void rx_ring_wrap_drains_multiple_descriptors() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);
        e1000e_test_access::install_reset_hook();
        assert(e1000e_test_access::probe(value, device) == 0);

        // Start two slots before the ring end so the drain wraps.
        e1000e_test_access::set_rx_cursor(value, astia::e1000e::rx_descriptor_count - 2);

        auto* rx = e1000e_test_access::rx_descriptors(value);

        const astia::u32 indices[] = {astia::e1000e::rx_descriptor_count - 2,
                                      astia::e1000e::rx_descriptor_count - 1, 0, 1};

        for (const astia::u32 index : indices) {
            rx[index].length = 64;
            rx[index].status = astia::e1000e::rx_status_descriptor_done;
        }

        e1000e_test_access::irq(value);

        assert(e1000e_test_access::rx_packets(value) == 4);
        assert(e1000e_test_access::rx_cursor(value) == 2);

        for (const astia::u32 index : indices) {
            assert(rx[index].status == 0);
        }
    }

    void rx_error_descriptor_is_dropped_and_rearmed() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);
        e1000e_test_access::install_reset_hook();
        assert(e1000e_test_access::probe(value, device) == 0);

        auto* rx = e1000e_test_access::rx_descriptors(value);

        rx[0].length = 64;
        rx[0].status = astia::e1000e::rx_status_descriptor_done;
        rx[0].errors = astia::e1000e::rx_error_cxe;

        e1000e_test_access::irq(value);

        assert(e1000e_test_access::rx_packets(value) == 0);
        assert(e1000e_test_access::rx_dropped(value) == 1);
        assert(rx[0].status == 0);
        assert(rx[0].errors == 0);
    }

    void link_change_interrupt_updates_link_flags() {
        reset_fake();
        make_registers();

        astia::hw::pci_device device{};
        e1000e                value{};

        make_device(device);
        e1000e_test_access::install_reset_hook();
        assert(e1000e_test_access::probe(value, device) == 0);

        value.clear_link_flags(astia::net::link_up);

        // STATUS.LU set, ICR reports a link status change.
        bar_memory[0x08] = 0x02;
        bar_memory[0xc0] =
            static_cast<unsigned char>(astia::e1000e::interrupt_link_status_change);

        e1000e_test_access::irq(value);

        assert((value.link_flags() & astia::net::link_up) != 0);

        bar_memory[0x08] = 0x00;
        bar_memory[0xc0] =
            static_cast<unsigned char>(astia::e1000e::interrupt_link_status_change);

        e1000e_test_access::irq(value);

        assert((value.link_flags() & astia::net::link_up) == 0);
    }
} // namespace

int main() {
    successful_probe_and_detach_release_everything();
    wrong_pci_identity_is_rejected();
    missing_register_bar_is_rejected();
    rx_descriptor_dispatch_drains_the_ring();
    rx_ring_wrap_drains_multiple_descriptors();
    rx_error_descriptor_is_dropped_and_rearmed();
    link_change_interrupt_updates_link_flags();

    return 0;
}
