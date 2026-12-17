#include "e1000e.hpp"

/* Spin-wait hint: x86 uses pause, AArch64 yield. */
static inline void cpu_relax_hint() {
#if defined(__x86_64__) || defined(__i386__)
    asm volatile("pause");
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

namespace {
    constexpr u32 tx_descriptor_bytes =
        astia::e1000e::tx_descriptor_count * sizeof(tx_descriptor);
    constexpr u32 rx_descriptor_bytes =
        astia::e1000e::rx_descriptor_count * sizeof(rx_descriptor);
    constexpr u32 descriptor_bytes = tx_descriptor_bytes + rx_descriptor_bytes;
    constexpr u32 descriptor_pages =
        (descriptor_bytes + astia::mm::page_size - 1u) / astia::mm::page_size;

    constexpr u32 rx_buffer_bytes =
        astia::e1000e::rx_descriptor_count * astia::e1000e::rx_buffer_size;
    constexpr u32 rx_buffer_pages =
        (rx_buffer_bytes + astia::mm::page_size - 1u) / astia::mm::page_size;

    /// The first controller version keeps every DMA buffer in the 32-bit
    /// window; the chip reaches above 4 GiB only with DAC enabled.
    constexpr u64 dma_physical_limit = 0xffffffffull;

    constexpr u32 rx_ring_limit = 32;

    u32 low32(u64 value) {
        return static_cast<u32>(value);
    }

    u32 high32(u64 value) {
        return static_cast<u32>(value >> 32);
    }
} // namespace

e1000e::device_state e1000e::state() const {
    return _state.load(astia::memory_order::acquire);
}

void e1000e::set_state(device_state value) {
    _state.store(value, astia::memory_order::release);
}

tx_descriptor* e1000e::tx_descriptors() const {
    return reinterpret_cast<tx_descriptor*>(_descriptor_dma.data());
}

rx_descriptor* e1000e::rx_descriptors() const {
    return reinterpret_cast<rx_descriptor*>(
        static_cast<astia::u8*>(_descriptor_dma.data()) + tx_descriptor_bytes);
}

u8* e1000e::rx_buffer(u32 index) const {
    return static_cast<astia::u8*>(_rx_dma.data()) +
           index * astia::e1000e::rx_buffer_size;
}

bool e1000e::physical_address_ok(u64 physical) const {
    return physical != UINT64_MAX && physical <= dma_physical_limit;
}

bool e1000e::power_on(astia::hw::pci_device* device) {
    for (u8 index = 0; index < device->capability_count; ++index) {
        if (device->capabilities[index].id != 0x01) // PCI power management
            continue;

        const u16 pmcsr_offset = static_cast<u16>(device->capabilities[index].offset + 4);
        u16       pmcsr        = 0;

        if (!astia::hw::pci_config_read16(device->bdf, pmcsr_offset, pmcsr))
            return false;

        if ((pmcsr & 3u) == 0) // already D0
            return true;

        e1000e_logs::info("waking from D%u", static_cast<u32>(pmcsr & 3u));

        pmcsr &= ~3u;

        if (!astia::hw::pci_config_write16(device->bdf, pmcsr_offset, pmcsr))
            return false;

        // PCIe requires 10 ms after the D0 transition before the function is
        // usable again.
        for (u32 wait = 0; wait < 200000; ++wait) {
            cpu_relax_hint();
        }

        return true;
    }

    return true;
}

bool e1000e::reset_hardware() {
    if (_reset_hook != nullptr)
        return _reset_hook();

    _registers.ref(_registers.ctrl) =
        _registers.ref(_registers.ctrl) | static_cast<u32>(astia::e1000e::ctrl_reset);

    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((_registers.ref(_registers.ctrl) &
             static_cast<u32>(astia::e1000e::ctrl_reset)) == 0)
            return true;

        cpu_relax_hint();
    }

    return false;
}

bool e1000e::configure_hardware() {
    const u64 descriptor_physical = _descriptor_dma.physical();

    if (!physical_address_ok(descriptor_physical) ||
        !physical_address_ok(_rx_dma.physical()))
        return false;

    // Mask everything while the rings are programmed.
    _registers.ref(_registers.interrupt_mask_clear) = ~u32{0};

    (void) _registers.ref(_registers.interrupt_cause);

    _registers.ref(_registers.rx_descriptor_low) =
        low32(descriptor_physical + tx_descriptor_bytes);
    _registers.ref(_registers.rx_descriptor_high) =
        high32(descriptor_physical + tx_descriptor_bytes);
    _registers.ref(_registers.rx_descriptor_length) = rx_descriptor_bytes;
    _registers.ref(_registers.rx_descriptor_head)   = 0;
    _registers.ref(_registers.rx_descriptor_tail) =
        astia::e1000e::rx_descriptor_count - 1;

    _registers.ref(_registers.tx_descriptor_low)    = low32(descriptor_physical);
    _registers.ref(_registers.tx_descriptor_high)   = high32(descriptor_physical);
    _registers.ref(_registers.tx_descriptor_length) = tx_descriptor_bytes;
    _registers.ref(_registers.tx_descriptor_head)   = 0;
    _registers.ref(_registers.tx_descriptor_tail)   = 0;

    auto* tx = tx_descriptors();
    auto* rx = rx_descriptors();

    for (u32 index = 0; index < astia::e1000e::tx_descriptor_count; ++index) {
        tx[index]           = {};
        _tx_owner[index]    = 0;
        _tx_requests[index] = {};
    }

    const u64 rx_buffer_physical = _rx_dma.physical();

    for (u32 index = 0; index < astia::e1000e::rx_descriptor_count; ++index) {
        const u64 buffer = rx_buffer_physical + index * astia::e1000e::rx_buffer_size;

        rx[index].buffer_low  = low32(buffer);
        rx[index].buffer_high = high32(buffer);
        rx[index].length      = 0;
        rx[index].checksum    = 0;
        rx[index].status      = 0;
        rx[index].errors      = 0;
        rx[index].special     = 0;
    }

    _tx_next   = 0;
    _rx_cursor = 0;

    _registers.ref(_registers.rx_control) =
        static_cast<u32>(astia::e1000e::rctl_enable |
                         astia::e1000e::rctl_broadcast_accept |
                         astia::e1000e::rctl_strip_ethernet_crc) |
        astia::e1000e::rctl_buffer_2048;

    _registers.ref(_registers.tx_control) =
        static_cast<u32>(astia::e1000e::tctl_enable |
                         astia::e1000e::tctl_pad_short_packets) |
        astia::e1000e::tctl_collision_threshold | astia::e1000e::tctl_collision_distance;

    // Link up with auto speed/duplex detection.
    _registers.ref(_registers.ctrl) =
        (_registers.ref(_registers.ctrl) &
         ~static_cast<u32>(astia::e1000e::ctrl_force_speed |
                           astia::e1000e::ctrl_force_duplex)) |
        static_cast<u32>(astia::e1000e::ctrl_set_link_up |
                         astia::e1000e::ctrl_auto_speed_detect);

    return true;
}

bool e1000e::wait_phy_idle() {
    // MDIC raises READY when the transaction completes; it stays set until
    // the next command is written.
    for (u32 spin = 0; spin < 2000000; ++spin) {
        if ((_registers.ref(_registers.mdi_control) & astia::e1000e::mdic_ready) != 0)
            return true;

        cpu_relax_hint();
    }

    return false;
}

bool e1000e::phy_write(u8 mii_register, u16 value) {
    _registers.ref(_registers.mdi_control) =
        astia::e1000e::mdic_write_value(mii_register, value);

    if (!wait_phy_idle())
        return false;

    return (_registers.ref(_registers.mdi_control) & astia::e1000e::mdic_error_bits) == 0;
}

u16 e1000e::phy_read(u8 mii_register) {
    _registers.ref(_registers.mdi_control) = astia::e1000e::mdic_read_value(mii_register);

    if (!wait_phy_idle())
        return 0xffffu;

    return static_cast<u16>(_registers.ref(_registers.mdi_control) &
                            astia::e1000e::mdic_data_mask);
}

bool e1000e::link_up() {
    return (_registers.ref(_registers.status) &
            static_cast<u32>(astia::e1000e::status_link_up)) != 0;
}

bool e1000e::wait_for_link(u64 timeout_ns) {
    const u64 start = astia::arch::timer_ns();

    // The attempt count bounds the wait when the early timer does not advance.
    for (u32 attempt = 0; attempt < 1000; ++attempt) {
        if (link_up())
            return true;

        for (u32 spin = 0; spin < 200000; ++spin) {
            cpu_relax_hint();
        }

        if (astia::arch::timer_ns() - start > timeout_ns)
            break;
    }

    return link_up();
}

void e1000e::dispatch_rx(u32 index, u32 length) {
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

void e1000e::drain_rx_irq() {
    auto* rx = rx_descriptors();

    for (u32 drained = 0; drained < rx_ring_limit; ++drained) {
        const u32 index = _rx_cursor;

        // The chip writes the descriptor behind the compiler's back.
        asm volatile("" ::: "memory");

        if (!astia::e1000e::rx_descriptor_completed(rx[index].status))
            break;

        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        const u32 length = rx[index].length;

        if (astia::e1000e::rx_descriptor_failed(rx[index].errors) ||
            length > astia::e1000e::rx_buffer_size) {
            ++_rx_dropped;
        }
        else {
            ++_rx_packets;
            dispatch_rx(index, length);
        }

        rx[index].status = 0;
        rx[index].errors = 0;

        // Hand the descriptor back and move the tail forward by one.
        _registers.ref(_registers.rx_descriptor_tail) = index;
        _rx_cursor = (index + 1u) % astia::e1000e::rx_descriptor_count;
    }
}

void e1000e::drain_tx_irq() {
    auto* tx_ring = tx_descriptors();

    for (u32 index = 0; index < astia::e1000e::tx_descriptor_count; ++index) {
        if (_tx_owner[index] == 0)
            continue;

        if (!astia::e1000e::tx_descriptor_completed(tx_ring[index].status))
            continue;

        const astia::net::tx_request request = _tx_requests[index];

        _tx_owner[index]    = 0;
        _tx_requests[index] = {};

        if (!tx().complete(request, 0))
            tx().abort_inflight(request, -5);
    }
}

void e1000e::quiesce_tx_locked() {
    _registers.ref(_registers.tx_control) = _registers.ref(_registers.tx_control) &
                                            ~static_cast<u32>(astia::e1000e::tctl_enable);

    for (u32 index = 0; index < astia::e1000e::tx_descriptor_count; ++index) {
        if (_tx_owner[index] == 0)
            continue;

        tx().abort_inflight(_tx_requests[index], -125);

        _tx_owner[index]    = 0;
        _tx_requests[index] = {};
    }
}

void e1000e::quiesce_tx(void* context) {
    auto* self = static_cast<e1000e*>(context);

    astia::arch::interrupt_spinlock_guard guard(self->_process);

    if (self->state() == device_state::detached)
        return;

    self->quiesce_tx_locked();
}

bool e1000e::enable_dma(astia::hw::pci_device* device) {
    if (device == nullptr || !astia::hw::pci_enable_bus_master(device))
        return false;

    _pci        = device;
    _bus_master = true;

    return true;
}

bool e1000e::disable_dma() {
    if (!_bus_master || _pci == nullptr)
        return true;

    if (!astia::hw::pci_disable_bus_master(_pci))
        return false;

    _bus_master = false;

    return true;
}

void e1000e::stop_device() {
    if (_registers.base() == nullptr)
        return;

    _registers.ref(_registers.interrupt_mask_clear) = ~u32{0};
    _registers.ref(_registers.rx_control)           = 0;
    _registers.ref(_registers.tx_control)           = 0;

    (void) _registers.ref(_registers.ctrl);
}

void e1000e::fail_attach() {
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

int e1000e::probe(astia::hw::pci_device* device) {
    if (!pci_match(device) || state() != device_state::detached)
        return -19;

    if (!power_on(device)) {
        e1000e_logs::info("power state restore failed");

        return -19;
    }

    if (!enable_dma(device) || !_bar.acquire(*device, astia::e1000e::register_bar)) {
        (void) disable_dma();

        _pci = nullptr;

        return -19;
    }

    struct attach_rollback {
        e1000e& owner;
        bool    committed = false;

        ~attach_rollback() {
            if (!committed)
                owner.fail_attach();
        }
    } guard{*this};

    const u64 mapped = _bar.base();
    if (mapped == 0)
        return -19;

    _registers = e1000e_regs(reinterpret_cast<volatile u8*>(mapped));

    if (!_descriptor_dma.allocate(descriptor_pages, true, dma_physical_limit) ||
        !_rx_dma.allocate(rx_buffer_pages, true, dma_physical_limit)) {
        e1000e_logs::info("dma allocation failed");

        return -12;
    }

    if (!reset_hardware()) {
        e1000e_logs::info("reset timed out");

        return -12;
    }

    u8   mac[6]{};
    bool mac_zero = true;

    const u32 mac_low  = _registers.ref(_registers.rx_address_low);
    const u16 mac_high = static_cast<u16>(_registers.ref(_registers.rx_address_high));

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
        e1000e_logs::warning(
            "RAR reads as zero; check the PCI BAR mapping and the reset");

    if (!configure_hardware()) {
        e1000e_logs::info("configure failed");

        return -12;
    }

    const bool linked = wait_for_link(3'000'000'000);

    set_kind(astia::net::link_kind::ethernet);
    set_mac(mac);
    set_mtu(1500);

    if (linked)
        add_link_flags(astia::net::link_up);
    else
        clear_link_flags(astia::net::link_up);

    tx().set_quiesce(&e1000e::quiesce_tx, this);
    tx().set_kick(&e1000e::kick_tx, this);

    const bool irq_attached = claim();

    set_state(irq_attached ? device_state::running : device_state::probed_no_irq);

    if (irq_attached) {
        _registers.ref(_registers.interrupt_mask_set) =
            static_cast<u32>(astia::e1000e::interrupt_rx_tx);
    }
    else {
        _registers.ref(_registers.interrupt_mask_clear) = ~u32{0};

        e1000e_irq::info("no irq source");
    }

    guard.committed = true;

    e1000e_logs::info("probe ok link=%d mac=%x:%x:%x:%x:%x:%x", linked ? 1 : 0, mac[0],
                      mac[1], mac[2], mac[3], mac[4], mac[5]);

    return 0;
}

void e1000e::irq() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return;

    const u32 cause = _registers.ref(_registers.interrupt_cause); // read clears

    if ((cause & static_cast<u32>(astia::e1000e::interrupt_link_status_change)) != 0) {
        if (link_up())
            add_link_flags(astia::net::link_up);
        else
            clear_link_flags(astia::net::link_up);
    }

    drain_rx_irq();
    drain_tx_irq();
    (void) service_tx();
    (void) poll_completions();
}

void e1000e::kick_tx(void* context) {
    (void) static_cast<e1000e*>(context)->service_tx();
}

int e1000e::submit(const astia::net::tx_request& request) {
    if ((state() != device_state::running && state() != device_state::probed_no_irq) ||
        request.data == nullptr || !physical_address_ok(request.physical) ||
        request.length == 0 || request.length > astia::e1000e::tx_max_frame ||
        request.reclaim == nullptr)
        return -22;

    return tx().submit(request);
}

unsigned e1000e::service_tx() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    auto* tx_ring = tx_descriptors();

    unsigned submitted = 0;

    astia::net::tx_request request{};

    while (_tx_owner[_tx_next] == 0 && tx().dequeue(request)) {
        const u32 index = _tx_next;

        _tx_requests[index] = request;
        _tx_owner[index]    = 1;

        tx_ring[index].buffer_low      = low32(request.physical);
        tx_ring[index].buffer_high     = high32(request.physical);
        tx_ring[index].length          = static_cast<u16>(request.length);
        tx_ring[index].checksum_offset = 0;
        tx_ring[index].command =
            static_cast<u8>(astia::e1000e::tx_descriptor_command(0) >> 24);
        tx_ring[index].status         = 0;
        tx_ring[index].checksum_start = 0;
        tx_ring[index].special        = 0;

        astia::atomic_thread_fence(astia::memory_order::seq_cst);

        _registers.ref(_registers.tx_descriptor_tail) =
            (_tx_next + 1u) % astia::e1000e::tx_descriptor_count;

        _tx_next = (_tx_next + 1u) % astia::e1000e::tx_descriptor_count;

        ++submitted;
    }

    return submitted;
}

unsigned e1000e::poll_completions() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    return tx().poll();
}

int e1000e::detach_process() {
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

int e1000e::packet_selftest() {
    // PHY loopback (BMCR bit 14) returns every transmitted frame to the RX
    // path, so one descriptor pair proves the DMA rings in both directions
    // without a wire or a peer.
    constexpr u32 frame_offset    = tx_descriptor_bytes + rx_descriptor_bytes;
    constexpr u32 frame_length    = 60;
    constexpr u8  ether_type_low  = 0xb5;
    constexpr u8  ether_type_high = 0x88;
    constexpr u8  pattern         = 0xa5;

    auto* frame = static_cast<astia::u8*>(_descriptor_dma.data()) + frame_offset;

    const u32 mac_low  = _registers.ref(_registers.rx_address_low);
    const u32 mac_high = _registers.ref(_registers.rx_address_high);

    for (u32 index = 0; index < frame_length; ++index) {
        frame[index] = 0;
    }

    for (u32 index = 0; index < 6; ++index) {
        const astia::u8 value =
            index < 4 ? static_cast<astia::u8>(mac_low >> (8 * index))
                      : static_cast<astia::u8>(mac_high >> (8 * (index - 4)));

        frame[index]     = value; // destination
        frame[6 + index] = value; // source
    }

    frame[12] = ether_type_high;
    frame[13] = ether_type_low;

    for (u32 index = 14; index < frame_length; ++index) {
        frame[index] = pattern;
    }

    const u16 saved_bmcr = phy_read(astia::e1000e::mii_bmcr);

    // Loopback at 100M full duplex with auto-negotiation off.
    if (!phy_write(astia::e1000e::mii_bmcr, 0x6100))
        return -5;

    auto* tx_ring = tx_descriptors();

    const u32 tx_index = _tx_next;

    tx_ring[tx_index].buffer_low      = low32(_descriptor_dma.physical() + frame_offset);
    tx_ring[tx_index].buffer_high     = high32(_descriptor_dma.physical() + frame_offset);
    tx_ring[tx_index].length          = frame_length;
    tx_ring[tx_index].checksum_offset = 0;
    tx_ring[tx_index].command =
        static_cast<u8>(astia::e1000e::tx_descriptor_command(0) >> 24);
    tx_ring[tx_index].status         = 0;
    tx_ring[tx_index].checksum_start = 0;
    tx_ring[tx_index].special        = 0;

    astia::atomic_thread_fence(astia::memory_order::seq_cst);

    _registers.ref(_registers.tx_descriptor_tail) =
        (tx_index + 1u) % astia::e1000e::tx_descriptor_count;

    bool received = false;

    for (u32 spin = 0; spin < 20000 && !received; ++spin) {
        auto* rx_ring = rx_descriptors();

        for (u32 drained = 0; drained < rx_ring_limit; ++drained) {
            const u32 index = _rx_cursor;

            asm volatile("" ::: "memory");

            if (!astia::e1000e::rx_descriptor_completed(rx_ring[index].status))
                break;

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            const u32 length = rx_ring[index].length;

            const u8* data = rx_buffer(index);

            if (!astia::e1000e::rx_descriptor_failed(rx_ring[index].errors) &&
                length >= frame_length && data[12] == ether_type_high &&
                data[13] == ether_type_low && data[14] == pattern)
                received = true;

            rx_ring[index].status = 0;
            rx_ring[index].errors = 0;

            _registers.ref(_registers.rx_descriptor_tail) = index;
            _rx_cursor = (index + 1u) % astia::e1000e::rx_descriptor_count;
        }

        for (u32 wait = 0; wait < 1000; ++wait) {
            cpu_relax_hint();
        }
    }

    const bool transmitted =
        astia::e1000e::tx_descriptor_completed(tx_ring[tx_index].status);

    tx_ring[tx_index] = {};
    _tx_next          = (tx_index + 1u) % astia::e1000e::tx_descriptor_count;

    (void) phy_write(astia::e1000e::mii_bmcr,
                     static_cast<u16>(saved_bmcr | 0x1000u | 0x0200u));

    e1000e_logs::info("packet selftest: tx done=%d rx=%d", transmitted ? 1 : 0,
                      received ? 1 : 0);

    return received ? 0 : -5;
}

int e1000e::selftest() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return -19;

    astia::arch::interrupt_spinlock_guard guard(_process);

    // MMIO round trip on the interrupt throttle register: plain RW, and
    // restored before any interrupt can be lost.
    const u32 saved = _registers.ref(_registers.interrupt_throttle);

    _registers.ref(_registers.interrupt_throttle) = 0x00000101u;

    const u32 observed = _registers.ref(_registers.interrupt_throttle);

    _registers.ref(_registers.interrupt_throttle) = saved;

    if (observed != 0x00000101u) {
        e1000e_logs::info("selftest: interrupt throttle reads back %x", observed);

        return -5;
    }

    // The PHY must answer a standard MII identification read.
    const u16 phy_id = phy_read(astia::e1000e::mii_phyid2);

    if (phy_id == 0xffffu || phy_id == 0) {
        e1000e_logs::info("selftest: phy id reads back %x", phy_id);

        return -5;
    }

    e1000e_logs::info("selftest ok phy id=%x", phy_id);

    return packet_selftest();
}

astia::net::netdev* e1000e::device() {
    return this;
}
