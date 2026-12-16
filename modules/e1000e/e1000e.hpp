#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/irq.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/netdev.hpp>

#include "e1000e_protocol.hpp"

using astia::i32;
using astia::i64;
using astia::u16;
using astia::u32;
using astia::u64;
using astia::u8;
using astia::usz;

using e1000e_logs = astia::log::context<"e1000e">;
using e1000e_irq  = e1000e_logs::child<"irq">;

using astia::e1000e::e1000e_regs;
using astia::e1000e::pci_match;
using astia::e1000e::rx_descriptor;
using astia::e1000e::tx_descriptor;
using astia::mm::dma_buffer;

using astia::hw::pci_mmio_region;

namespace astia::e1000e {
    enum class device_state : u32 {
        detached,
        probed_no_irq,
        running,
        stopping,
    };
}

struct e1000e_test_access;

class e1000e final : public astia::net::netdev, public astia::dev::irqable {
    public:
    e1000e() : astia::net::netdev("e1000e", this) {}

    astia::net::netdev* device();

    void irq() override;

    static void kick_tx(void* context);

    int probe(astia::hw::pci_device* device);

    int submit(const astia::net::tx_request& request);

    unsigned service_tx();

    unsigned poll_completions();

    int detach_process();

    int selftest();

    int packet_selftest();

    private:
    friend struct e1000e_test_access;

    using device_state = astia::e1000e::device_state;

    astia::hw::pci_device*      _pci        = nullptr;
    bool                        _bus_master = false;
    pci_mmio_region             _bar;
    e1000e_regs                 _registers;
    dma_buffer                  _descriptor_dma;
    dma_buffer                  _rx_dma;
    astia::atomic<device_state> _state{device_state::detached};

    static inline bool (*_reset_hook)() = nullptr;

    astia::core::spinlock  _process{};
    u32                    _tx_next    = 0;
    u32                    _rx_cursor  = 0;
    u32                    _rx_packets = 0;
    u32                    _rx_dropped = 0;
    astia::net::tx_request _tx_requests[astia::e1000e::tx_descriptor_count]{};
    u32                    _tx_owner[astia::e1000e::tx_descriptor_count]{};

    device_state state() const;

    void set_state(device_state value);

    tx_descriptor* tx_descriptors() const;

    rx_descriptor* rx_descriptors() const;

    u8* rx_buffer(u32 index) const;

    bool physical_address_ok(u64 physical) const;

    bool power_on(astia::hw::pci_device* device);

    bool reset_hardware();

    bool configure_hardware();

    bool wait_phy_idle();

    bool phy_write(u8 mii_register, u16 value);

    u16 phy_read(u8 mii_register);

    bool link_up();

    bool wait_for_link(u64 timeout_ns);

    void dispatch_rx(u32 index, u32 length);

    void drain_rx_irq();

    void drain_tx_irq();

    /// Called with `_process` held: stops the transmitter and aborts every
    /// descriptor the device may still be DMA-ing from.
    void quiesce_tx_locked();

    static void quiesce_tx(void* context);

    bool enable_dma(astia::hw::pci_device* device);

    bool disable_dma();

    void stop_device();

    void fail_attach();
};
