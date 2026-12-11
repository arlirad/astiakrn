#include "rtl8139.hpp"

device_state rtl8139::state() const {
    return _state.load(astia::memory_order::acquire);
}

void rtl8139::set_state(device_state value) {
    _state.store(value, astia::memory_order::release);
}

uint8_t* rtl8139::rx_buffer() const {
    return _rx_ring_dma ? static_cast<uint8_t*>(_rx_ring_dma.data()) : nullptr;
}

bool rtl8139::physical_address_ok(uint64_t physical) const {
    return physical != UINT64_MAX && physical <= UINT32_MAX;
}

bool rtl8139::reset_hardware() {
    if (_reset_hook != nullptr)
        return _reset_hook();

    _registers.write8(register_offset::command, astia::rtl8139::command_reset);

    for (uint32_t spin = 0; spin < 1000000; ++spin) {
        if ((_registers.read8(register_offset::command) &
             astia::rtl8139::command_reset) == 0)
            return true;

        asm volatile("pause");
    }

    return false;
}

bool rtl8139::configure_hardware() {
    if (!physical_address_ok(_rx_ring_dma.physical()))
        return false;

    _registers.write32(register_offset::rx_buffer_start,
                       static_cast<uint32_t>(_rx_ring_dma.physical()));
    _registers.write32(register_offset::rx_config, (3u << 8) | 0x0fu);
    _registers.write32(register_offset::tx_config, 6u << 8);
    _registers.write8(register_offset::command,
                      astia::rtl8139::command_receiver_enable |
                          astia::rtl8139::command_transmitter_enable);
    _registers.write16(register_offset::interrupt_status, 0xffffu);
    _registers.write16(register_offset::interrupt_mask, astia::rtl8139::interrupt_rx_tx);
    _registers.write16(register_offset::current_address,
                       astia::rtl8139::capr_for_cursor(_rx_ring.cursor()));

    return true;
}

void rtl8139::dispatch_rx(const rx_packet& packet) {
    astia::net::packet_view view{};

    view.first       = {packet.view.first.data, packet.view.first.length};
    view.second      = {packet.view.second.data, packet.view.second.length};
    view.length      = packet.view.length;
    view.wire_length = packet.view.wire_length;

    astia::net::netdev::dispatch_rx(view);
}

void rtl8139::publish_cursor(uint16_t cursor, bool dropped) {
    if (dropped)
        ++_rx_dropped;

    _registers.write16(register_offset::current_address,
                       astia::rtl8139::capr_for_cursor(cursor));
}

void rtl8139::drain_rx_irq() {
    const uint16_t hardware_cursor =
        static_cast<uint16_t>(_registers.read16(register_offset::current_buffer) &
                              (astia::rtl8139::rx_ring_size - 1u));

    (void) astia::rtl8139::drain_rx(
        _rx_ring, hardware_cursor, astia::rtl8139::rx_drain_limit,
        [this](const rx_packet& packet) { dispatch_rx(packet); },
        [this](uint16_t cursor, bool dropped) { publish_cursor(cursor, dropped); });
}

void rtl8139::drain_tx_irq() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    for (uint32_t index = 0; index < astia::rtl8139::tx_descriptor_count; ++index) {
        if (_tx_ring.state(index) != tx_slot_state::device)
            continue;

        const uint32_t status = _registers.read32(rtl8139_offset_for(
            static_cast<uint16_t>(register_offset::tx_status0) + index * 4u));

        if ((status & astia::rtl8139::tx_status_own) == 0)
            continue;

        tx_request completed{};

        if (!_tx_ring.complete(index, completed))
            continue;

        const int result = (status & astia::rtl8139::tx_status_ok) != 0 ? 0 : -5;

        if (tx().complete(completed, result))
            _tx_ring.release(index);
        else
            _tx_ring.restore(index);
    }
}

void rtl8139::quiesce_tx_locked() {
    _registers.write8(register_offset::command,
                      _registers.read8(register_offset::command) &
                          ~astia::rtl8139::command_transmitter_enable);

    for (uint32_t index = 0; index < astia::rtl8139::tx_descriptor_count; ++index) {
        const tx_request* request = _tx_ring.request(index);
        if (request == nullptr)
            continue;

        if (_tx_ring.state(index) == tx_slot_state::device)
            tx().abort_inflight(*request, -125);

        _tx_ring.release(index);
    }
}

void rtl8139::quiesce_tx(void* context) {
    auto* self = static_cast<rtl8139*>(context);

    astia::arch::interrupt_spinlock_guard guard(self->_process);

    if (self->state() == device_state::detached)
        return;

    self->quiesce_tx_locked();
}

bool rtl8139::enable_dma(astia::hw::pci_device* device) {
    if (device == nullptr || !astia::hw::pci_enable_bus_master(device))
        return false;

    _pci        = device;
    _bus_master = true;

    return true;
}

bool rtl8139::disable_dma() {
    if (!_bus_master || _pci == nullptr)
        return true;

    if (!astia::hw::pci_disable_bus_master(_pci))
        return false;

    _bus_master = false;

    return true;
}

void rtl8139::stop_device() {
    if (!_registers.valid())
        return;

    _registers.write16(register_offset::interrupt_mask, 0);
    _registers.write8(register_offset::command, 0);
    (void) _registers.read8(register_offset::command);
}

void rtl8139::fail_attach() {
    stop_device();
    (void) disable_dma();
    _rx_ring_dma.release();
    (void) _bar.release();

    _registers = {};
    _pci       = nullptr;
    _tx_next   = 0;

    set_state(device_state::detached);
}

int rtl8139::attach(astia::hw::pci_device* device) {
    if (!pci_match(device) || state() != device_state::detached)
        return -19;

    uint8_t bar = 0xff;

    for (uint8_t index = 0; index < device->bar_count && index < 6; ++index) {
        if (device->bars[index].present && !device->bars[index].io) {
            bar = index;

            break;
        }
    }

    if (bar == 0xff)
        return -19;

    if (!enable_dma(device) || !_bar.acquire(*device, bar)) {
        (void) disable_dma();

        _pci = nullptr;

        return -19;
    }

    struct attach_rollback {
        rtl8139& owner;
        bool     committed = false;

        ~attach_rollback() {
            if (!committed)
                owner.fail_attach();
        }
    } guard{*this};

    const uint64_t mapped = _bar.base();
    const uint64_t size   = _bar.length();

    if (mapped == 0 || size < 0x100)
        return -19;

    _registers = register_file(reinterpret_cast<volatile uint8_t*>(mapped), size);

    if (!_rx_ring_dma.allocate(astia::rtl8139::rx_ring_pages, true) ||
        !reset_hardware() || !configure_hardware())
        return -12;

    _rx_ring.reset(rx_buffer());

    uint8_t mac[6]{};

    for (unsigned i = 0; i < 6; ++i) {
        mac[i] = _registers.read8(rtl8139_offset_for(i));
    }

    set_kind(astia::net::link_kind::ethernet);
    set_mac(mac);
    set_mtu(1500);
    add_link_flags(astia::net::link_up);
    set_generation(_generation);
    tx().set_quiesce(&rtl8139::quiesce_tx, this);
    tx().set_kick(&rtl8139::kick_tx, this);

    const bool irq_attached = claim();

    set_state(irq_attached ? device_state::running : device_state::probed_no_irq);

    if (!irq_attached) {
        _registers.write16(register_offset::interrupt_mask, 0);
        rtl8139_irq::info("no irq source");
    }

    guard.committed = true;

    rtl8139_logs::info("probe ok");

    return 0;
}

void rtl8139::irq() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return;

    const uint16_t status = _registers.read16(register_offset::interrupt_status);

    if (status != 0 && status != 0xffff)
        _registers.write16(register_offset::interrupt_status, status);

    // Drain from the ring cursors, not only from the status bits: a
    // packet can arrive between the status read and the ack write,
    // and its bit would be cleared without being serviced.
    drain_rx_irq();
    drain_tx_irq();
    (void) service_tx();
    (void) poll_completions();
}

void rtl8139::kick_tx(void* context) {
    (void) static_cast<rtl8139*>(context)->service_tx();
}

int rtl8139::probe(astia::hw::pci_device* device) {
    return attach(device);
}

int rtl8139::submit(const tx_request& request) {
    if ((state() != device_state::running && state() != device_state::probed_no_irq) ||
        request.data == nullptr || request.physical > UINT32_MAX || request.length == 0 ||
        request.length > astia::rtl8139::tx_max_frame || request.reclaim == nullptr)
        return -22;

    return tx().submit(request);
}

unsigned rtl8139::service_tx() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    unsigned submitted = 0;

    tx_request request{};

    // The device starts the descriptor at its own cursor and advances
    // on success; writing descriptors out of order stalls the queue.
    while (_tx_ring.state(_tx_next) == tx_slot_state::free && tx().dequeue(request)) {
        const unsigned slot_index = _tx_next;

        if (!_tx_ring.claim(slot_index, request))
            break;

        _registers.write32(
            rtl8139_offset_for(static_cast<uint16_t>(register_offset::tx_address0) +
                               slot_index * 4u),
            request.physical);
        _registers.write32(
            rtl8139_offset_for(static_cast<uint16_t>(register_offset::tx_status0) +
                               slot_index * 4u),
            request.length);

        _tx_next = (_tx_next + 1u) % astia::rtl8139::tx_descriptor_count;

        ++submitted;
    }

    return submitted;
}

unsigned rtl8139::poll_completions() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    return tx().poll();
}

int rtl8139::reset_process() {
    if (state() == device_state::detached)
        return -19;

    if (!release())
        return -16;

    tx().set_kick(nullptr, nullptr);
    tx().reset();

    {
        astia::arch::interrupt_spinlock_guard guard(_process);

        _registers.write16(register_offset::interrupt_mask, 0);
        _registers.write8(register_offset::command, 0);

        ++_generation;

        if (_generation == 0)
            _generation = 1;

        set_generation(_generation);

        if (!reset_hardware() || !configure_hardware()) {
            set_state(device_state::reset);

            return -5;
        }

        const bool irq_attached = claim();

        set_state(irq_attached ? device_state::running : device_state::probed_no_irq);

        if (!irq_attached) {
            _registers.write16(register_offset::interrupt_mask, 0);
            rtl8139_irq::info("no irq source");
        }

        tx().set_quiesce(&rtl8139::quiesce_tx, this);
        tx().set_kick(&rtl8139::kick_tx, this);
    }

    return 0;
}

int rtl8139::detach_process() {
    if (state() == device_state::detached && !_bar)
        return 0;

    if (state() != device_state::detached) {
        {
            astia::arch::interrupt_spinlock_guard guard(_process);

            // Publish the teardown state before stopping the device so
            // an interrupt callback that starts now returns without
            // touching either the controller or the queue.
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

        _rx_ring_dma.release();

        _pci       = nullptr;
        _registers = {};
        _tx_next   = 0;

        set_state(device_state::detached);
    }

    return 0;
}

int rtl8139::selftest() {
    return astia::rtl8139::run_tx_selftest(*this, *this, &rtl8139::kick_tx, this);
}

void rtl8139::initialize() {
    _rx_ring.initialize();
    _tx_ring.initialize();

    _tx_next = 0;
}

astia::net::netdev* rtl8139::device() {
    return this;
}
