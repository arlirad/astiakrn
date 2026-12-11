#pragma once

#include <astia/acpi.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/name.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timer.hpp>
#include <astia/dev/irq.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/registry.hpp>

#include "rtl8139_protocol.hpp"
#include "rtl8139_selftest.hpp"
#include "rtl8139_teardown.hpp"

using rtl8139_logs = astia::log::context<"rtl8139">;
using rtl8139_irq  = rtl8139_logs::child<"irq">;

using astia::mm::dma_buffer;
using astia::rtl8139::bounded_spsc_queue;
using astia::rtl8139::device_state;
using astia::rtl8139::packet_view;
using astia::rtl8139::pci_match;
using astia::rtl8139::register_file;
using astia::rtl8139::register_offset;
using astia::rtl8139::rx_packet;
using astia::rtl8139::rx_ring;
using astia::rtl8139::tx_request;
using astia::rtl8139::tx_ring;
using astia::rtl8139::tx_slot_state;

using astia::hw::pci_mmio_region;

inline register_offset rtl8139_offset_for(uint16_t offset) {
    return static_cast<register_offset>(offset);
}

struct rtl8139_test_access;

class rtl8139 final : public astia::net::netdev, public astia::dev::irqable {
    public:
    rtl8139() : astia::net::netdev("rtl8139", this) {}

    private:
    friend struct rtl8139_test_access;

    astia::hw::pci_device*      _pci        = nullptr;
    bool                        _bus_master = false;
    pci_mmio_region             _bar;
    register_file               _registers;
    dma_buffer                  _rx_ring_dma;
    rx_ring                     _rx_ring;
    tx_ring                     _tx_ring;
    astia::atomic<device_state> _state{device_state::detached};
    static inline bool (*_reset_hook)() = nullptr;

    uint64_t              _generation = 1;
    astia::core::spinlock _process{};
    uint32_t              _tx_next    = 0;
    uint32_t              _rx_dropped = 0;

    device_state state() const;

    void set_state(device_state value);

    uint8_t* rx_buffer() const;

    bool physical_address_ok(uint64_t physical) const;

    bool reset_hardware();

    bool configure_hardware();

    void dispatch_rx(const rx_packet& packet);

    void publish_cursor(uint16_t cursor, bool dropped);

    void drain_rx_irq();

    void drain_tx_irq();

    /// Called with `_process` held: stops the transmitter and aborts
    /// every descriptor the device may still be DMA-ing from.
    void quiesce_tx_locked();

    static void quiesce_tx(void* context);

    bool enable_dma(astia::hw::pci_device* device);

    bool disable_dma();

    void stop_device();

    void fail_attach();

    int attach(astia::hw::pci_device* device);

    public:
    void irq() override;

    static void kick_tx(void* context);

    int probe(astia::hw::pci_device* device);

    int submit(const tx_request& request);

    unsigned service_tx();

    unsigned poll_completions();

    int reset_process();

    int detach_process();

    int selftest();

    void initialize();

    astia::net::netdev* device();
};
