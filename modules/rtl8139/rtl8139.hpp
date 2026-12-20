#pragma once

#include <astia/acpi.hpp>
#include <astia/arch/cpu.hpp>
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

using astia::i32;
using astia::i64;
using astia::u16;
using astia::u32;
using astia::u64;
using astia::u8;
using astia::usz;

using rtl8139_logs = astia::log::context<"rtl8139">;
using rtl8139_irq  = rtl8139_logs::child<"irq">;

using astia::mm::dma_buffer;
using astia::rtl8139::bounded_spsc_queue;
using astia::rtl8139::device_state;
using astia::rtl8139::packet_view;
using astia::rtl8139::pci_match;
using astia::rtl8139::rtl8139_regs;
using astia::rtl8139::rx_packet;
using astia::rtl8139::rx_ring;
using astia::rtl8139::tx_request;
using astia::rtl8139::tx_ring;
using astia::rtl8139::tx_slot_state;

using astia::hw::pci_mmio_region;

struct rtl8139_test_access;

class rtl8139 final : public astia::net::netdev, public astia::dev::irqable {
    public:
    rtl8139() : astia::net::netdev("rtl8139", this) {}

    astia::net::netdev* device();

    void irq() override;

    static void kick_tx(void* context);

    int probe(astia::hw::pci_device* device);

    int submit(const tx_request& request);

    unsigned service_tx();

    unsigned poll_completions();

    int detach_process();

    int selftest();

    private:
    friend struct rtl8139_test_access;

    astia::hw::pci_device* _pci        = nullptr;
    bool                   _bus_master = false;
    pci_mmio_region        _bar;
    rtl8139_regs           _registers;
    dma_buffer             _rx_ring_dma;
    /// Device (bus) addresses of the RX ring and of each live TX descriptor,
    /// translated through the PCI DMA window.  Zero means no mapping.
    u64                         _rx_bus       = 0;
    u64                         _rx_bus_bytes = 0;
    u64                         _tx_bus[astia::rtl8139::tx_descriptor_count]{};
    u64                         _tx_bus_bytes[astia::rtl8139::tx_descriptor_count]{};
    bool                        _tx_logged = false;
    rx_ring                     _rx_ring;
    tx_ring                     _tx_ring;
    astia::atomic<device_state> _state{device_state::detached};
    static inline bool (*_reset_hook)() = nullptr;

    astia::core::spinlock _process{};
    u32                   _tx_next = 0;
    // Touched from interrupt context (irq()), so plain increments would be a
    // read-modify-write race as soon as more than one CPU runs the handler.
    astia::atomic<u32> _rx_dropped{0};
    astia::atomic<u32> _irq_count{0};
    astia::atomic<u32> _rx_packets{0};
    astia::atomic<u32> _tx_completed{0};

    device_state state() const;

    void set_state(device_state value);

    u8* rx_buffer() const;

    bool dma_address_ok(u64 address) const;

    /// Translate the RX ring into the device address space.  False when the
    /// platform DMA window (or its TCE budget) cannot map it.
    bool map_rx_dma();

    void unmap_rx_dma();

    /// Drop the mapping of one TX descriptor after the device released it.
    void unmap_tx_dma(u32 index);

    bool reset_hardware();

    bool configure_hardware();

    void dispatch_rx(const rx_packet& packet);

    void publish_cursor(u16 cursor, bool dropped);

    unsigned drain_rx_irq();

    unsigned drain_tx_irq();

    /// Called with `_process` held: stops the transmitter and aborts
    /// every descriptor the device may still be DMA-ing from.
    void quiesce_tx_locked();

    static void quiesce_tx(void* context);

    bool enable_dma(astia::hw::pci_device* device);

    bool disable_dma();

    void stop_device();

    void fail_attach();

    int attach(astia::hw::pci_device* device);
};
