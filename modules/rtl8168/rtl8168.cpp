#include "rtl8168.hpp"

#include <astia/arch/cpu.hpp>

namespace {
    constexpr u32 tx_descriptor_bytes =
        astia::rtl8168::tx_descriptor_count * sizeof(astia::rtl8168::tx_descriptor);
    constexpr u32 rx_descriptor_bytes =
        astia::rtl8168::rx_descriptor_count * sizeof(astia::rtl8168::rx_descriptor);
    constexpr u32 descriptor_bytes = tx_descriptor_bytes + rx_descriptor_bytes;
    constexpr u32 descriptor_pages =
        (descriptor_bytes + astia::mm::page_size - 1u) / astia::mm::page_size;

    constexpr u32 rx_buffer_bytes =
        astia::rtl8168::rx_descriptor_count * astia::rtl8168::rx_buffer_size;
    constexpr u32 rx_buffer_pages =
        (rx_buffer_bytes + astia::mm::page_size - 1u) / astia::mm::page_size;

    /// The C+ descriptors carry 64-bit addresses, but the chip only reaches
    /// above 4 GiB with PCI DAC enabled; the first driver version keeps every
    /// DMA buffer in the 32-bit window.
    constexpr u64 dma_physical_limit = 0xffffffffull;

    constexpr u32 rx_ring_limit = 32;

    constexpr u32 tx_config_value = (3u << 24) | (7u << 8) | (1u << 7);
    constexpr u32 rx_config_value = (1u << 15) | (1u << 14) | (1u << 11) | (7u << 8) |
                                    (1u << 3) | (1u << 2) | (1u << 1);

    // The pre-8168G chips have no auto-FIFO bit and no early-RX-off.
    constexpr u32 tx_config_value_legacy = (3u << 24) | (7u << 8);
    constexpr u32 rx_config_value_legacy =
        (1u << 15) | (7u << 8) | (1u << 3) | (1u << 2) | (1u << 1);

    /// The PHY needs about 20 us after a completed command before the next
    /// one may be issued; there is no sleep in this context, so spin.
    void phy_settle() {
        for (u32 spin = 0; spin < 5000; ++spin) {
            astia::arch::cpu::relax();
        }
    }

    constexpr u32 max_tx_packet_size_8168h  = 0x27;
    constexpr u32 max_tx_packet_size_legacy = 0x3b;

    astia::u32 low32(astia::u64 value) {
        return static_cast<astia::u32>(value);
    }

    astia::u32 high32(astia::u64 value) {
        return static_cast<astia::u32>(value >> 32);
    }
} // namespace

rtl8168::device_state rtl8168::state() const {
    return _state.load(astia::memory_order::acquire);
}

void rtl8168::set_state(device_state value) {
    _state.store(value, astia::memory_order::release);
}

astia::rtl8168::tx_descriptor* rtl8168::tx_descriptors() const {
    return reinterpret_cast<astia::rtl8168::tx_descriptor*>(_descriptor_dma.data());
}

astia::rtl8168::rx_descriptor* rtl8168::rx_descriptors() const {
    return reinterpret_cast<astia::rtl8168::rx_descriptor*>(
        static_cast<astia::u8*>(_descriptor_dma.data()) + tx_descriptor_bytes);
}

u8* rtl8168::rx_buffer(u32 index) const {
    return static_cast<astia::u8*>(_rx_dma.data()) +
           index * astia::rtl8168::rx_buffer_size;
}

bool rtl8168::physical_address_ok(u64 physical) const {
    return physical != UINT64_MAX && physical <= dma_physical_limit;
}

bool rtl8168::reset_hardware() {
    if (_reset_hook != nullptr)
        return _reset_hook();

    _registers.ref(_registers.command) = astia::rtl8168::command_reset;

    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((_registers.ref(_registers.command) &
             static_cast<u8>(astia::rtl8168::command_reset)) == 0)
            return true;

        astia::arch::cpu::relax();
    }

    return false;
}

bool rtl8168::configure_hardware() {
    const u64 descriptor_physical = _descriptor_dma.physical();

    if (!physical_address_ok(descriptor_physical) ||
        !physical_address_ok(_rx_dma.physical()))
        return false;

    _registers.ref(_registers.interrupt_mask)   = 0;
    _registers.ref(_registers.interrupt_status) = 0xffffu;

    _registers.ref(_registers.tx_descriptor_low)  = low32(descriptor_physical);
    _registers.ref(_registers.tx_descriptor_high) = high32(descriptor_physical);
    _registers.ref(_registers.rx_descriptor_low) =
        low32(descriptor_physical + tx_descriptor_bytes);
    _registers.ref(_registers.rx_descriptor_high) =
        high32(descriptor_physical + tx_descriptor_bytes);

    _registers.ref(_registers.rx_max_size) = astia::rtl8168::rx_buffer_size;

    _registers.ref(_registers.config9346) = astia::rtl8168::config_unlock;

    if (_chip == astia::rtl8168::chip::rtl8168h) {
        _registers.at<astia::core::le<u8>>(0xec) = max_tx_packet_size_8168h;

        // The 8168G/H family keeps the RXDV gate closed after reset; frames
        // are dropped until it is opened.
        _registers.ref(_registers.misc) =
            _registers.ref(_registers.misc) & ~astia::rtl8168::rx_dv_gate;
    }
    else {
        _registers.at<astia::core::le<u8>>(0xec) = max_tx_packet_size_legacy;

        // Reset the TX FIFO pointer, then keep SPI disabled as r8169 does
        // for the 8168E.
        _registers.ref(_registers.misc) =
            _registers.ref(_registers.misc) | astia::rtl8168::misc_tx_fifo_reset;
        _registers.ref(_registers.misc) =
            _registers.ref(_registers.misc) & ~astia::rtl8168::misc_tx_fifo_reset;
        _registers.ref(_registers.config5) =
            _registers.ref(_registers.config5) & ~astia::rtl8168::config5_spi_enable;

        initialize_embedded_phy();
    }

    auto* tx = tx_descriptors();
    auto* rx = rx_descriptors();

    for (u32 index = 0; index < astia::rtl8168::tx_descriptor_count; ++index) {
        tx[index]           = {};
        _tx_owner[index]    = 0;
        _tx_requests[index] = {};
    }

    const u64 rx_buffer_physical = _rx_dma.physical();

    for (u32 index = 0; index < astia::rtl8168::rx_descriptor_count; ++index) {
        const u64 buffer = rx_buffer_physical + index * astia::rtl8168::rx_buffer_size;

        rx[index].opts2        = 0;
        rx[index].address_low  = low32(buffer);
        rx[index].address_high = high32(buffer);
        rx[index].opts1        = astia::rtl8168::rx_descriptor_opts1(
            astia::rtl8168::rx_buffer_size,
            index + 1 == astia::rtl8168::rx_descriptor_count);
    }

    _tx_next   = 0;
    _rx_cursor = 0;

    _registers.ref(_registers.config9346) = astia::rtl8168::config_lock;

    // r8169 enables the engines first and programs RxConfig/TxConfig after:
    // configuration written while the engines are off can be ignored.
    _registers.ref(_registers.command) = astia::rtl8168::command_receiver_enable |
                                         astia::rtl8168::command_transmitter_enable;

    if (_chip == astia::rtl8168::chip::rtl8168h) {
        _registers.ref(_registers.rx_config) = rx_config_value;
        _registers.ref(_registers.tx_config) = tx_config_value;
    }
    else {
        _registers.ref(_registers.rx_config) = rx_config_value_legacy;
        _registers.ref(_registers.tx_config) = tx_config_value_legacy;
    }

    return true;
}

bool rtl8168::power_on(astia::hw::pci_device* device) {
    for (u8 index = 0; index < device->capability_count; ++index) {
        if (device->capabilities[index].id != 0x01) // PCI power management
            continue;

        const u16 pmcsr_offset = static_cast<u16>(device->capabilities[index].offset + 4);
        u16       pmcsr        = 0;

        if (!astia::hw::pci_config_read16(device->bdf, pmcsr_offset, pmcsr))
            return false;

        if ((pmcsr & 3u) == 0) // already D0
            return true;

        rtl8168_logs::info("waking from D%u", static_cast<u32>(pmcsr & 3u));

        pmcsr &= ~3u;

        if (!astia::hw::pci_config_write16(device->bdf, pmcsr_offset, pmcsr))
            return false;

        // PCIe requires 10 ms after the D0 transition before the function is
        // usable again.
        for (u32 wait = 0; wait < 200000; ++wait) {
            astia::arch::cpu::relax();
        }

        return true;
    }

    return true;
}

bool rtl8168::initialize_embedded_phy() {
    struct ephy_fix {
        u8  ephy_register;
        u16 mask;
        u16 bits;
    };

    // rtl8168e_1: the embedded PHY settings r8169 applies in
    // rtl_hw_start_8168e_1().
    constexpr ephy_fix fixes[] = {
        {0x00, 0x0200, 0x0100}, {0x00, 0x0000, 0x0004}, {0x06, 0x0002, 0x0001},
        {0x06, 0x0000, 0x0030}, {0x07, 0x0000, 0x2000}, {0x00, 0x0000, 0x0020},
        {0x03, 0x5800, 0x2000}, {0x03, 0x0000, 0x0001}, {0x01, 0x0800, 0x1000},
        {0x07, 0x0000, 0x4000}, {0x1e, 0x0000, 0x2000}, {0x19, 0xffff, 0xfe6c},
        {0x0a, 0x0000, 0x0040},
    };

    for (const ephy_fix& fix : fixes) {
        const u16 current = ephy_read(fix.ephy_register) & fix.mask;

        if (!ephy_write(fix.ephy_register, static_cast<u16>(current | fix.bits))) {
            rtl8168_logs::warning("ephy write timed out reg=%x", fix.ephy_register);

            return false;
        }
    }

    return true;
}

bool rtl8168::wait_phy_flag(u32 offset) {
    // The generic timer is not reliable this early in the boot, so the wait
    // is a bounded spin budget rather than a wall-clock deadline.
    for (u32 spin = 0; spin < 2000000; ++spin) {
        if ((_registers.at<astia::core::le<u32>>(offset) & 0x80000000u) != 0)
            return true;

        astia::arch::cpu::relax();
    }

    return false;
}

bool rtl8168::wait_phy_idle(u32 offset) {
    // The generic timer is not reliable this early in the boot, so the wait
    // is a bounded spin budget rather than a wall-clock deadline.
    for (u32 spin = 0; spin < 2000000; ++spin) {
        if ((_registers.at<astia::core::le<u32>>(offset) & 0x80000000u) == 0)
            return true;

        astia::arch::cpu::relax();
    }

    return false;
}

bool rtl8168::phy_write(u8 mii_register, u16 value) {
    // The classic PHYAR window answers on both generations.  The 8168G/H
    // OCP path (GPHY_OCP) additionally needs the paged-access bring-up, so it
    // stays in the protocol header for later.
    _registers.ref(_registers.phy_access) =
        astia::rtl8168::phyar_write_value(mii_register, value);

    const bool done = wait_phy_idle(0x60);

    phy_settle();

    return done;
}

u16 rtl8168::phy_read(u8 mii_register) {
    _registers.ref(_registers.phy_access) =
        astia::rtl8168::phyar_read_value(mii_register);

    // A PHYAR read completes by raising the flag; the data is valid after.
    if (!wait_phy_flag(0x60))
        return 0xffffu;

    const u16 value = static_cast<u16>(_registers.ref(_registers.phy_access) &
                                       astia::rtl8168::phyar_data_mask);

    phy_settle();

    return value;
}

bool rtl8168::ephy_write(u8 ephy_register, u16 value) {
    _registers.ref(_registers.ephy_access) =
        astia::rtl8168::ephyar_write_value(ephy_register, value);

    return wait_phy_idle(0x80);
}

u16 rtl8168::ephy_read(u8 ephy_register) {
    _registers.ref(_registers.ephy_access) =
        astia::rtl8168::ephyar_read_value(ephy_register);

    if (!wait_phy_flag(0x80))
        return 0xffffu;

    return static_cast<u16>(_registers.ref(_registers.ephy_access) &
                            astia::rtl8168::ephyar_data_mask);
}

bool rtl8168::start_auto_negotiation() {
    u16 bmcr = phy_read(astia::rtl8168::mii_bmcr);
    if (bmcr == 0xffffu)
        return false;

    bmcr &= ~(1u << 11);            // leave power-down
    bmcr |= (1u << 12) | (1u << 9); // enable and restart auto-negotiation

    return phy_write(astia::rtl8168::mii_bmcr, bmcr);
}

bool rtl8168::wait_for_link(u64 timeout_ns) {
    const u64 start = astia::arch::timer_ns();

    // The attempt count bounds the wait when the early timer does not advance.
    for (u32 attempt = 0; attempt < 1000; ++attempt) {
        if (link_up())
            return true;

        for (u32 spin = 0; spin < 200000; ++spin) {
            astia::arch::cpu::relax();
        }

        if (astia::arch::timer_ns() - start > timeout_ns)
            break;
    }

    return link_up();
}

int rtl8168::arp_probe(u32 target_ip) {
    // The descriptor block has a spare tail after both rings; use it as the
    // DMA source of the probe frame instead of allocating another buffer.
    constexpr u32 frame_offset = tx_descriptor_bytes + rx_descriptor_bytes;
    constexpr u32 frame_length = 42;

    auto* frame = static_cast<astia::u8*>(_descriptor_dma.data()) + frame_offset;

    const u32 mac_low  = _registers.ref(_registers.id0);
    const u16 mac_high = _registers.ref(_registers.id4);

    for (u32 index = 0; index < 6; ++index) {
        frame[index] = 0xff;
    } // broadcast

    for (u32 index = 0; index < 6; ++index) {
        const astia::u8 value =
            index < 4 ? static_cast<astia::u8>(mac_low >> (8 * index))
                      : static_cast<astia::u8>(mac_high >> (8 * (index - 4)));

        frame[6 + index]  = value; // source
        frame[22 + index] = value; // sender hardware address
    }

    frame[12] = 0x08;
    frame[13] = 0x06; // ARP

    const auto store16 = [&](u32 offset, u16 value) {
        frame[offset]     = static_cast<astia::u8>(value);
        frame[offset + 1] = static_cast<astia::u8>(value >> 8);
    };

    store16(14, 1);      // ethernet
    store16(16, 0x0800); // ipv4

    frame[18] = 6;
    frame[19] = 4;

    store16(20, 1); // request

    for (u32 index = 0; index < 4; ++index) {
        frame[28 + index] = 0;
    } // sender protocol address 0.0.0.0 (probe)

    for (u32 index = 0; index < 6; ++index) {
        frame[32 + index] = 0;
    }

    for (u32 index = 0; index < 4; ++index) {
        frame[38 + index] = static_cast<astia::u8>(target_ip >> (8 * (3 - index)));
    }

    auto* tx_ring = tx_descriptors();

    const u32 tx_index = _tx_next;

    tx_ring[tx_index].address_low  = low32(_descriptor_dma.physical() + frame_offset);
    tx_ring[tx_index].address_high = high32(_descriptor_dma.physical() + frame_offset);
    tx_ring[tx_index].opts2        = 0;

    astia::atomic_thread_fence(astia::memory_order::seq_cst);

    tx_ring[tx_index].opts1 = astia::rtl8168::tx_descriptor_opts1(frame_length);

    _registers.ref(_registers.tx_poll) = astia::rtl8168::tx_poll_normal_priority;

    bool replied = false;

    for (u32 spin = 0; spin < 10000 && !replied; ++spin) {
        auto* rx_ring = rx_descriptors();

        for (u32 drained = 0; drained < rx_ring_limit; ++drained) {
            const u32 index = _rx_cursor;

            asm volatile("" ::: "memory");

            const u32 opts1 = rx_ring[index].opts1.get();

            if (!astia::rtl8168::descriptor_completed(opts1))
                break;

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            const u32 length = astia::rtl8168::rx_length(opts1);

            if (!astia::rtl8168::rx_failed(opts1) && length >= frame_length) {
                const astia::u8* data = rx_buffer(index);

                const bool is_arp   = data[12] == 0x08 && data[13] == 0x06;
                const bool is_reply = is_arp && data[20] == 0x02 && data[21] == 0x00;
                const bool from_target =
                    is_arp && ((static_cast<astia::u32>(data[28]) << 24) |
                               (static_cast<astia::u32>(data[29]) << 16) |
                               (static_cast<astia::u32>(data[30]) << 8) |
                               static_cast<astia::u32>(data[31])) == target_ip;

                if (is_reply && from_target)
                    replied = true;
            }

            ++_rx_packets;
            dispatch_rx(index, length);

            rx_ring[index].opts1 = astia::rtl8168::rx_descriptor_opts1(
                astia::rtl8168::rx_buffer_size,
                index + 1 == astia::rtl8168::rx_descriptor_count);
            _rx_cursor = (index + 1u) % astia::rtl8168::rx_descriptor_count;
        }

        for (u32 wait = 0; wait < 5000; ++wait) {
            astia::arch::cpu::relax();
        }
    }

    const bool transmitted =
        astia::rtl8168::descriptor_completed(tx_ring[tx_index].opts1);

    tx_ring[tx_index] = {};

    rtl8168_logs::info("arp probe %x: tx done=%d reply=%d", target_ip,
                       transmitted ? 1 : 0, replied ? 1 : 0);

    return replied ? 0 : -5;
}

bool rtl8168::link_up() {
    // BMSR latches a link loss; a discarded read reports the current state.
    (void) phy_read(astia::rtl8168::mii_bmsr);

    const u16 bmsr = phy_read(astia::rtl8168::mii_bmsr);

    // An unanswered PHY read is all ones, which would fake the link bit.
    return bmsr != 0xffffu &&
           (bmsr & static_cast<u16>(astia::rtl8168::bmsr_link_status)) != 0;
}

void rtl8168::dispatch_rx(u32 index, u32 length) {
    if (length <= 4)
        return;

    astia::net::packet_view view{};

    const u32 payload = length - 4; // the frame length carries the FCS

    view.first       = {rx_buffer(index), payload};
    view.second      = {};
    view.length      = payload;
    view.wire_length = payload;

    astia::net::netdev::dispatch_rx(view);
}

void rtl8168::drain_rx_irq() {
    auto* rx = rx_descriptors();

    for (u32 drained = 0; drained < rx_ring_limit; ++drained) {
        const u32 index = _rx_cursor;

        // The chip writes the descriptor behind the compiler's back.
        asm volatile("" ::: "memory");

        const u32 opts1 = rx[index].opts1.get();

        if (!astia::rtl8168::descriptor_completed(opts1))
            break;

        // OWN is cleared by the chip only after the frame landed in the
        // buffer; order the buffer reads after that observation.
        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        const u32 length = astia::rtl8168::rx_length(opts1);

        if (astia::rtl8168::rx_failed(opts1) || length > astia::rtl8168::rx_buffer_size) {
            ++_rx_dropped;
        }
        else {
            ++_rx_packets;
            dispatch_rx(index, length);
        }

        rx[index].opts1 = astia::rtl8168::rx_descriptor_opts1(
            astia::rtl8168::rx_buffer_size,
            index + 1 == astia::rtl8168::rx_descriptor_count);

        _rx_cursor = (index + 1u) % astia::rtl8168::rx_descriptor_count;
    }
}

void rtl8168::drain_tx_irq() {
    auto* tx_ring = tx_descriptors();

    for (u32 index = 0; index < astia::rtl8168::tx_descriptor_count; ++index) {
        if (_tx_owner[index] == 0)
            continue;

        if (!astia::rtl8168::descriptor_completed(tx_ring[index].opts1))
            continue;

        astia::net::tx_request request = _tx_requests[index];

        _tx_owner[index]    = 0;
        _tx_requests[index] = {};

        if (tx().complete(request, 0))
            continue;

        tx().abort_inflight(request, -5);
    }
}

void rtl8168::quiesce_tx_locked() {
    _registers.ref(_registers.command) =
        _registers.ref(_registers.command) &
        ~static_cast<u8>(astia::rtl8168::command_transmitter_enable);

    for (u32 index = 0; index < astia::rtl8168::tx_descriptor_count; ++index) {
        if (_tx_owner[index] == 0)
            continue;

        tx().abort_inflight(_tx_requests[index], -125);

        _tx_owner[index]    = 0;
        _tx_requests[index] = {};
    }
}

void rtl8168::quiesce_tx(void* context) {
    auto* self = static_cast<rtl8168*>(context);

    astia::arch::interrupt_spinlock_guard guard(self->_process);

    if (self->state() == device_state::detached)
        return;

    self->quiesce_tx_locked();
}

bool rtl8168::enable_dma(astia::hw::pci_device* device) {
    if (device == nullptr || !astia::hw::pci_enable_bus_master(device))
        return false;

    _pci        = device;
    _bus_master = true;

    return true;
}

bool rtl8168::disable_dma() {
    if (!_bus_master || _pci == nullptr)
        return true;

    if (!astia::hw::pci_disable_bus_master(_pci))
        return false;

    _bus_master = false;

    return true;
}

void rtl8168::stop_device() {
    if (_registers.base() == nullptr)
        return;

    _registers.ref(_registers.interrupt_mask) = 0;
    _registers.ref(_registers.command)        = 0;

    (void) _registers.ref(_registers.command);
}

void rtl8168::fail_attach() {
    stop_device();
    (void) disable_dma();
    _rx_dma.release();
    _descriptor_dma.release();
    (void) _bar.release();

    _registers = {};
    _pci       = nullptr;
    _tx_next   = 0;
    _rx_cursor = 0;

    set_state(device_state::detached);
}

int rtl8168::probe(astia::hw::pci_device* device) {
    if (!pci_match(device) || state() != device_state::detached)
        return -19;

    if (!device->bars[astia::rtl8168::register_bar].present ||
        device->bars[astia::rtl8168::register_bar].io)
        return -19;

    // A previous driver may have left the function in D3hot, with the PHY
    // unpowered; wake it before touching the registers.
    if (!power_on(device)) {
        rtl8168_logs::info("power state restore failed");

        return -19;
    }

    if (!enable_dma(device) || !_bar.acquire(*device, astia::rtl8168::register_bar)) {
        (void) disable_dma();

        _pci = nullptr;

        return -19;
    }

    struct attach_rollback {
        rtl8168& owner;
        bool     committed = false;

        ~attach_rollback() {
            if (!committed)
                owner.fail_attach();
        }
    } guard{*this};

    const u64 mapped = _bar.base();

    if (mapped == 0 || _bar.length() < astia::rtl8168::register_bytes)
        return -19;

    _registers = rtl8168_regs(reinterpret_cast<volatile u8*>(mapped));

    if (!_descriptor_dma.allocate(descriptor_pages, true, dma_physical_limit) ||
        !_rx_dma.allocate(rx_buffer_pages, true, dma_physical_limit)) {
        rtl8168_logs::info("dma allocation failed");

        return -12;
    }

    if (!reset_hardware()) {
        rtl8168_logs::info("reset timed out");

        return -12;
    }

    u8   mac[6]{};
    bool mac_zero = true;

    const u32 mac_low  = _registers.ref(_registers.id0);
    const u16 mac_high = _registers.ref(_registers.id4);

    mac[0] = static_cast<u8>(mac_low);
    mac[1] = static_cast<u8>(mac_low >> 8);
    mac[2] = static_cast<u8>(mac_low >> 16);
    mac[3] = static_cast<u8>(mac_low >> 24);
    mac[4] = static_cast<u8>(mac_high);
    mac[5] = static_cast<u8>(mac_high >> 8);

    for (unsigned index = 0; index < 6; ++index) {
        mac_zero = mac_zero && mac[index] == 0;
    }

    if (mac_zero)
        rtl8168_logs::warning(
            "IDR reads as zero; check the PCI BAR mapping and the reset");

    const u32 tx_config = _registers.ref(_registers.tx_config);
    const u32 xid       = astia::rtl8168::xid_of(tx_config);

    _chip = astia::rtl8168::chip_of(xid);

    if (_chip == astia::rtl8168::chip::unknown) {
        rtl8168_logs::info("unsupported XID=%x", xid);

        return -19;
    }

    rtl8168_logs::info("chip=%s",
                       _chip == astia::rtl8168::chip::rtl8168h ? "8168H" : "8168E");

    if (!configure_hardware()) {
        rtl8168_logs::info("configure failed");

        return -12;
    }

    (void) start_auto_negotiation();

    // Auto-negotiation may still be running: publish the interface with the
    // link state as found and track the link through the LinkChg interrupt.
    const bool linked = link_up();

    set_kind(astia::net::link_kind::ethernet);
    set_mac(mac);
    set_mtu(1500);

    if (linked)
        add_link_flags(astia::net::link_up);
    else
        clear_link_flags(astia::net::link_up);

    tx().set_quiesce(&rtl8168::quiesce_tx, this);
    tx().set_kick(&rtl8168::kick_tx, this);

    const bool irq_attached = claim();

    set_state(irq_attached ? device_state::running : device_state::probed_no_irq);

    if (!irq_attached) {
        _registers.ref(_registers.interrupt_mask) = 0;

        rtl8168_irq::info("no irq source");
    }
    else {
        _registers.ref(_registers.interrupt_mask) = astia::rtl8168::interrupt_rx_tx;
    }

    guard.committed = true;

    rtl8168_logs::info("probe ok link=%d", linked ? 1 : 0);

    return 0;
}

void rtl8168::irq() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return;

    const u16 status = _registers.ref(_registers.interrupt_status);

    if (status != 0 && status != 0xffff)
        _registers.ref(_registers.interrupt_status) = status;

    if ((status & static_cast<u16>(astia::rtl8168::interrupt_link_change)) != 0) {
        if (link_up())
            add_link_flags(astia::net::link_up);
        else
            clear_link_flags(astia::net::link_up);
    }

    // Drain from the ring cursors, not only from the status bits: a frame
    // can arrive between the status read and the ack write.
    drain_rx_irq();
    drain_tx_irq();
    (void) service_tx();
    (void) poll_completions();
}

void rtl8168::kick_tx(void* context) {
    (void) static_cast<rtl8168*>(context)->service_tx();
}

int rtl8168::submit(const astia::net::tx_request& request) {
    if ((state() != device_state::running && state() != device_state::probed_no_irq) ||
        request.data == nullptr || !physical_address_ok(request.physical) ||
        request.length == 0 || request.length > astia::rtl8168::tx_max_frame ||
        request.reclaim == nullptr)
        return -22;

    return tx().submit(request);
}

unsigned rtl8168::service_tx() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    auto* tx_ring = tx_descriptors();

    unsigned submitted = 0;

    astia::net::tx_request request{};

    while (_tx_owner[_tx_next] == 0 && tx().dequeue(request)) {
        const u32 index = _tx_next;

        _tx_requests[index] = request;
        _tx_owner[index]    = 1;

        tx_ring[index].address_low  = low32(request.physical);
        tx_ring[index].address_high = high32(request.physical);
        tx_ring[index].opts2        = 0;

        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        tx_ring[index].opts1 = astia::rtl8168::tx_descriptor_opts1(
            request.length, index + 1 == astia::rtl8168::tx_descriptor_count);

        _tx_next = (_tx_next + 1u) % astia::rtl8168::tx_descriptor_count;

        ++submitted;
    }

    if (submitted != 0)
        _registers.ref(_registers.tx_poll) = astia::rtl8168::tx_poll_normal_priority;

    return submitted;
}

unsigned rtl8168::poll_completions() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    return tx().poll();
}

int rtl8168::detach_process() {
    if (state() == device_state::detached && !_bar)
        return 0;

    if (state() != device_state::detached) {
        {
            astia::arch::interrupt_spinlock_guard guard(_process);

            // Publish the teardown state before stopping the device so an
            // interrupt callback that starts now returns without touching
            // the controller or the queue.
            set_state(device_state::stopping);

            stop_device();

            if (!disable_dma())
                return -16;
        }

        if (!release())
            return -16;

        tx().set_kick(nullptr, nullptr);
        tx().reset();
    }

    if (!_bar.release())
        return -16;

    {
        astia::arch::interrupt_spinlock_guard guard(_process);

        _rx_dma.release();
        _descriptor_dma.release();

        _pci       = nullptr;
        _registers = {};
        _tx_next   = 0;
        _rx_cursor = 0;

        set_state(device_state::detached);
    }

    return 0;
}

int rtl8168::selftest() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return -19;

    astia::arch::interrupt_spinlock_guard guard(_process);

    // MMIO round trip on a register this driver owns: the mask is restored
    // before any interrupt can be lost.
    const u16 saved = _registers.ref(_registers.interrupt_mask);

    _registers.ref(_registers.interrupt_mask) = 0x0101u;

    const u16 observed = _registers.ref(_registers.interrupt_mask);

    _registers.ref(_registers.interrupt_mask) = saved;

    if (observed != 0x0101u) {
        rtl8168_logs::info("selftest: interrupt mask reads back %x", observed);

        return -5;
    }

    const bool linked = wait_for_link(3'000'000'000);

    rtl8168_logs::info("rx packets=%u dropped=%u bmsr=%x anlpar=%x link=%d", _rx_packets,
                       _rx_dropped, phy_read(astia::rtl8168::mii_bmsr),
                       phy_read(astia::rtl8168::mii_anlpar), linked ? 1 : 0);

    if (linked)
        (void) arp_probe(192u << 24 | 168u << 16 | 0u << 8 | 1u); // 192.168.0.1

    // The PHY must answer a standard MII identification read.
    const u16 phy_id = phy_read(astia::rtl8168::mii_phyid2);

    if (phy_id == 0xffffu || phy_id == 0) {
        rtl8168_logs::info("selftest: phy id reads back %x", phy_id);

        return -5;
    }

    return 0;
}

astia::net::netdev* rtl8168::device() {
    return this;
}
