#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/irq.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/netdev.hpp>

#include "rtl8168_protocol.hpp"

using astia::i32;
using astia::i64;
using astia::u16;
using astia::u32;
using astia::u64;
using astia::u8;
using astia::usz;

using rtl8168_logs = astia::log::context<"rtl8168">;
using rtl8168_irq  = rtl8168_logs::child<"irq">;

using astia::mm::dma_buffer;
using astia::rtl8168::pci_match;
using astia::rtl8168::rtl8168_regs;

using astia::hw::pci_mmio_region;

namespace astia::rtl8168 {
    enum class device_state : u32 {
        detached,
        probed_no_irq,
        running,
        stopping,
    };
}

struct rtl8168_test_access;

class rtl8168 final : public astia::net::netdev, public astia::dev::irqable {
    public:
    rtl8168() : astia::net::netdev("rtl8168", this) {}

    astia::net::netdev* device();

    void irq() override;

    static void kick_tx(void* context);

    int probe(astia::hw::pci_device* device);

    int submit(const astia::net::tx_request& request);

    unsigned service_tx();

    unsigned poll_completions();

    int detach_process();

    int selftest();

    private:
    friend struct rtl8168_test_access;

    using device_state = astia::rtl8168::device_state;

    astia::hw::pci_device*      _pci        = nullptr;
    bool                        _bus_master = false;
    pci_mmio_region             _bar;
    rtl8168_regs                _registers;
    dma_buffer                  _descriptor_dma;
    dma_buffer                  _rx_dma;
    astia::atomic<device_state> _state{device_state::detached};

    astia::rtl8168::chip _chip = astia::rtl8168::chip::unknown;

    static inline bool (*_reset_hook)() = nullptr;

    astia::core::spinlock  _process{};
    u32                    _tx_next    = 0;
    u32                    _rx_cursor  = 0;
    u32                    _rx_dropped = 0;
    u32                    _rx_packets = 0;
    astia::net::tx_request _tx_requests[astia::rtl8168::tx_descriptor_count]{};
    u32                    _tx_owner[astia::rtl8168::tx_descriptor_count]{};

    device_state state() const;

    void set_state(device_state value);

    astia::rtl8168::tx_descriptor* tx_descriptors() const;

    astia::rtl8168::rx_descriptor* rx_descriptors() const;

    u8* rx_buffer(u32 index) const;

    bool physical_address_ok(u64 physical) const;

    bool power_on(astia::hw::pci_device* device);

    bool initialize_embedded_phy();

    bool reset_hardware();

    bool configure_hardware();

    bool wait_phy_idle(u32 offset);

    bool wait_phy_flag(u32 offset);

    bool start_auto_negotiation();

    bool wait_for_link(u64 timeout_ns);

    int arp_probe(u32 target_ip);

    bool phy_write(u8 mii_register, u16 value);

    u16 phy_read(u8 mii_register);

    bool ephy_write(u8 ephy_register, u16 value);

    u16 ephy_read(u8 ephy_register);

    bool link_up();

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
