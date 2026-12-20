#include "rtl8139.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/page_map.hpp>

#if defined(__powerpc64__)
#include "../../src/plat/pseries/console.hpp"

namespace astia::arch::ppc64 {
    bool read_hpte_debug(u64 virt, u64& hpte_v, u64& hpte_r, u64& hpte_index);
    u32  slb_entries_debug(u64* esids, u64* vsids, u32 capacity);
}
#endif

device_state rtl8139::state() const {
    return _state.load(astia::memory_order::acquire);
}

void rtl8139::set_state(device_state value) {
    _state.store(value, astia::memory_order::release);
}

u8* rtl8139::rx_buffer() const {
    return _rx_ring_dma ? static_cast<u8*>(_rx_ring_dma.data()) : nullptr;
}

bool rtl8139::physical_address_ok(u64 physical) const {
    return physical != UINT64_MAX && physical <= UINT32_MAX;
}

bool rtl8139::reset_hardware() {
    if (_reset_hook != nullptr)
        return _reset_hook();

    _registers.ref(_registers.command) = astia::rtl8139::command_reset;

    for (u32 spin = 0; spin < 1000000; ++spin) {
        if ((_registers.ref(_registers.command) & astia::rtl8139::command_reset) == 0)
            return true;

        astia::arch::cpu::relax();
    }

    return false;
}

bool rtl8139::configure_hardware() {
    if (!physical_address_ok(_rx_ring_dma.physical()))
        return false;

    _registers.ref(_registers.rx_buffer_start) =
        static_cast<u32>(_rx_ring_dma.physical());
    _registers.ref(_registers.rx_config) = (3u << 8) | 0x0fu;
    _registers.ref(_registers.command)   = astia::rtl8139::command_receiver_enable |
                                         astia::rtl8139::command_transmitter_enable;
    _registers.ref(_registers.tx_config)        = 6u << 8;
    _registers.ref(_registers.interrupt_status) = 0xffffu;
    _registers.ref(_registers.interrupt_mask)   = astia::rtl8139::interrupt_rx_tx;
    _registers.ref(_registers.current_address) =
        astia::rtl8139::capr_for_cursor(_rx_ring.cursor());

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

void rtl8139::publish_cursor(u16 cursor, bool dropped) {
    if (dropped)
        _rx_dropped.add_fetch(1, astia::memory_order::relaxed);

    _registers.ref(_registers.current_address) = astia::rtl8139::capr_for_cursor(cursor);
}

unsigned rtl8139::drain_rx_irq() {
    const u16 hardware_cursor = static_cast<u16>(
        _registers.ref(_registers.current_buffer) & (astia::rtl8139::rx_ring_size - 1u));

    return astia::rtl8139::drain_rx(
        _rx_ring, hardware_cursor, astia::rtl8139::rx_drain_limit,
        [this](const rx_packet& packet) { dispatch_rx(packet); },
        [this](u16 cursor, bool dropped) { publish_cursor(cursor, dropped); });
}

unsigned rtl8139::drain_tx_irq() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    unsigned reclaimed = 0;

    for (u32 index = 0; index < astia::rtl8139::tx_descriptor_count; ++index) {
        if (_tx_ring.state(index) != tx_slot_state::device)
            continue;

        const u32 status = _registers.at<astia::core::le<u32>>(0x10 + index * 4u);

        if ((status & astia::rtl8139::tx_status_own) == 0)
            continue;

        tx_request completed{};

        if (!_tx_ring.complete(index, completed))
            continue;

        ++reclaimed;

        const int result = (status & astia::rtl8139::tx_status_ok) != 0 ? 0 : -5;

        if (tx().complete(completed, result))
            _tx_ring.release(index);
        else
            _tx_ring.restore(index);
    }

    return reclaimed;
}

void rtl8139::quiesce_tx_locked() {
    _registers.ref(_registers.command) =
        _registers.ref(_registers.command) & ~astia::rtl8139::command_transmitter_enable;

    for (u32 index = 0; index < astia::rtl8139::tx_descriptor_count; ++index) {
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
    if (_registers.base() == nullptr)
        return;

    _registers.ref(_registers.interrupt_mask) = 0;
    _registers.ref(_registers.command)        = 0;

    (void) _registers.ref(_registers.command);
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
#if defined(__powerpc64__)
    astia::plat::pseries::console{0}.write_line("rtl8139: attach enter");
#endif

    if (!pci_match(device) || state() != device_state::detached)
        return -19;

    u8 bar = 0xff;

    for (u8 index = 0; index < device->bar_count && index < 6; ++index) {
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

#if defined(__powerpc64__)
        astia::plat::pseries::console{0}.write_line("rtl8139: bar acquire FAILED");
#endif

        return -19;
    }

#if defined(__powerpc64__)
    astia::plat::pseries::console{0}.write_line("rtl8139: bar acquired");
#endif

    struct attach_rollback {
        rtl8139& owner;
        bool     committed = false;

        ~attach_rollback() {
            if (!committed)
                owner.fail_attach();
        }
    } guard{*this};

    const u64 mapped = _bar.base();
    const u64 size   = _bar.length();

    {
        auto out = astia::plat::pseries::console{0};
        out.write("rtl8139: mapped=");
        out.write_hex(mapped, 16);
        out.write(" size=");
        out.write_hex(size, 8);
        out.write_line("");
    }

    {
        auto out = astia::plat::pseries::console{0};

        auto* map = astia::arch::kernel_page_map();
        const u64 physical = map != nullptr ? map->translate(mapped) : 0;
        u64       hpte_v   = 0;
        u64       hpte_r   = 0;
        u64       hpte_idx = 0;
        const bool hpte_ok = astia::arch::ppc64::read_hpte_debug(
            mapped, hpte_v, hpte_r, hpte_idx);
        const volatile u8* raw = reinterpret_cast<const volatile u8*>(mapped);

        out.write("rtl8139: pa=");
        out.write_hex(physical, 16);
        out.write(" hpte=");
        out.write_hex(hpte_ok ? hpte_v : 0, 16);
        out.write(":");
        out.write_hex(hpte_ok ? hpte_r : 0, 16);
        out.write(" idx=");
        out.write_hex(hpte_idx, 8);
        out.write(" idr=");
        out.write_hex(raw[0], 2);
        out.write(" cmd=");
        out.write_hex(raw[0x37], 2);
        out.write_line("");

        u64 esids[16]{};
        u64 vsids[16]{};
        const u32 slb_count = astia::arch::ppc64::slb_entries_debug(esids, vsids, 16);

        for (u32 i = 0; i < slb_count; ++i) {
            out.write("rtl8139: slb esid=");
            out.write_hex(esids[i], 16);
            out.write(" vsid=");
            out.write_hex(vsids[i], 16);
            out.write_line("");
        }
    }

    if (mapped == 0 || size < 0x100)
        return -19;

    _registers = rtl8139_regs(reinterpret_cast<volatile u8*>(mapped));

    if (!_rx_ring_dma.allocate(astia::rtl8139::rx_ring_pages, true)) {
        astia::plat::pseries::console{0}.write_line("rtl8139: rx dma FAILED");
        return -12;
    }

    if (!reset_hardware()) {
        astia::plat::pseries::console{0}.write_line("rtl8139: reset FAILED");
        return -12;
    }

    if (!configure_hardware()) {
        astia::plat::pseries::console{0}.write_line("rtl8139: configure FAILED");
        return -12;
    }

    _rx_ring.reset(rx_buffer());

    u8   mac[6]{};
    bool mac_zero = true;

    for (unsigned i = 0; i < 6; ++i) {
        mac[i]   = _registers.at<u8>(i);
        mac_zero = mac_zero && mac[i] == 0;
    }

    if (mac_zero)
        rtl8139_logs::warning(
            "IDR reads as zero; check the PCI BAR mapping and the reset");

#if defined(__powerpc64__)
    {
        auto out = astia::plat::pseries::console{0};

        auto* map = astia::arch::kernel_page_map();
        const u64 physical = map != nullptr ? map->translate(mapped) : 0;
        u64       hpte_v   = 0;
        u64       hpte_r   = 0;
        u64       hpte_idx = 0;
        const bool hpte_ok = astia::arch::ppc64::read_hpte_debug(
            mapped, hpte_v, hpte_r, hpte_idx);
        const volatile u8* raw = reinterpret_cast<const volatile u8*>(mapped);

        out.write("rtl8139: va=");
        out.write_hex(mapped, 16);
        out.write(" pa=");
        out.write_hex(physical, 16);
        out.write(" hpte=");
        out.write_hex(hpte_ok ? hpte_v : 0, 16);
        out.write(":");
        out.write_hex(hpte_ok ? hpte_r : 0, 16);
        out.write(" idx=");
        out.write_hex(hpte_idx, 8);
        out.write(" idr=");
        out.write_hex(raw[0], 2);
        out.write(":");
        out.write_hex(raw[1], 2);
        out.write_line("");
    }
#endif

    set_kind(astia::net::link_kind::ethernet);
    set_mac(mac);
    set_mtu(1500);
    add_link_flags(astia::net::link_up);
    tx().set_quiesce(&rtl8139::quiesce_tx, this);
    tx().set_kick(&rtl8139::kick_tx, this);

    const bool irq_attached = claim();

    set_state(irq_attached ? device_state::running : device_state::probed_no_irq);

    if (!irq_attached) {
        _registers.ref(_registers.interrupt_mask) = 0;

        rtl8139_irq::info("no irq source");
    }

    guard.committed = true;

    rtl8139_logs::info("probe ok");

    return 0;
}

void rtl8139::irq() {
    if (state() != device_state::running && state() != device_state::probed_no_irq)
        return;

    const u32 irq_count = _irq_count.add_fetch(1, astia::memory_order::relaxed);

    const u16 status = _registers.ref(_registers.interrupt_status);

    if (status != 0 && status != 0xffff)
        _registers.ref(_registers.interrupt_status) = status;

    // Drain from the ring cursors, not only from the status bits: a
    // packet can arrive between the status read and the ack write,
    // and its bit would be cleared without being serviced.
    const unsigned received = drain_rx_irq();
    if (received != 0) {
        const u32 packets = _rx_packets.add_fetch(received, astia::memory_order::relaxed);
        if (packets == received)
            rtl8139_irq::info("rx packet irq=%u count=%u", irq_count, packets);
    }

    const unsigned reclaimed = drain_tx_irq();
    if (reclaimed != 0) {
        const u32 completed =
            _tx_completed.add_fetch(reclaimed, astia::memory_order::relaxed);
        if (completed == reclaimed)
            rtl8139_irq::info("tx completion irq=%u count=%u", irq_count, completed);
    }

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

        _registers.at<astia::core::le<u32>>(0x20 + slot_index * 4u) = request.physical;
        _registers.at<astia::core::le<u32>>(0x10 + slot_index * 4u) =
            astia::rtl8139::tx_length{request.length};

        _tx_next = (_tx_next + 1u) % astia::rtl8139::tx_descriptor_count;

        ++submitted;
    }

    return submitted;
}

unsigned rtl8139::poll_completions() {
    astia::arch::interrupt_spinlock_guard guard(_process);

    return tx().poll();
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

astia::net::netdev* rtl8139::device() {
    return this;
}
