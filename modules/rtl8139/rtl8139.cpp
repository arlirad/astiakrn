#include "rtl8139.hpp"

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
#include "rtl8139_teardown.hpp"

namespace {
    using rtl8139_logs     = astia::log::context<"rtl8139">;
    using rtl8139_irq      = rtl8139_logs::child<"irq">;
    using rtl8139_selftest = rtl8139_logs::child<"selftest">;
} // namespace

namespace {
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

    register_offset offset_for(uint16_t offset) {
        return static_cast<register_offset>(offset);
    }

#if defined(ASTIA_RTL8139_TEARDOWN_TEST) || defined(ASTIA_RTL8139_START_TEST)
    struct rtl8139_test_access;
#endif

    class rtl8139 final : public astia::net::netdev, public astia::dev::irqable {
        public:
        rtl8139() : astia::net::netdev("rtl8139", this) {}

        private:
#if defined(ASTIA_RTL8139_TEARDOWN_TEST) || defined(ASTIA_RTL8139_START_TEST)
        friend struct rtl8139_test_access;
#endif

        astia::hw::pci_device*      _pci        = nullptr;
        bool                        _bus_master = false;
        pci_mmio_region             _bar;
        register_file               _registers;
        dma_buffer                  _rx_ring_dma;
        rx_ring                     _rx_ring;
        tx_ring                     _tx_ring;
        astia::dev::irq*            _irq = nullptr;
        astia::atomic<device_state> _state{device_state::detached};
#ifdef ASTIA_RTL8139_START_TEST
        static inline bool (*_reset_hook)() = nullptr;
#endif

        uint64_t              _generation = 1;
        astia::core::spinlock _process{};
        unsigned              _tx_selftest_reclaimed = 0;
        uint32_t              _tx_next               = 0;
        uint32_t              _rx_dropped            = 0;

        static void tx_selftest_reclaim(void* context, const tx_request*, int status) {
            auto* controller = static_cast<rtl8139*>(context);

            if (controller != nullptr && status == 0)
                ++controller->_tx_selftest_reclaimed;
        }

        device_state state() const {
            return _state.load(astia::memory_order::acquire);
        }

        void set_state(device_state value) {
            _state.store(value, astia::memory_order::release);
        }

        uint8_t* rx_buffer() const {
            return _rx_ring_dma ? static_cast<uint8_t*>(_rx_ring_dma.data()) : nullptr;
        }

        bool physical_address_ok(uint64_t physical) const {
            return physical != UINT64_MAX && physical <= UINT32_MAX;
        }

        bool reset_hardware() {
#ifdef ASTIA_RTL8139_START_TEST
            if (_reset_hook != nullptr)
                return _reset_hook();
#endif
            _registers.write8(register_offset::command, astia::rtl8139::command_reset);

            for (uint32_t spin = 0; spin < 1000000; ++spin) {
                if ((_registers.read8(register_offset::command) &
                     astia::rtl8139::command_reset) == 0)
                    return true;

                asm volatile("pause");
            }

            return false;
        }

        bool configure_hardware() {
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
            _registers.write16(register_offset::interrupt_mask,
                               astia::rtl8139::interrupt_rx_tx);
            _registers.write16(register_offset::current_address,
                               astia::rtl8139::capr_for_cursor(_rx_ring.cursor()));

            return true;
        }

        bool request_irq() {
            return _irq != nullptr && _irq->attach(*this);
        }

        bool release_irq() {
            if (_irq == nullptr)
                return true;

            return _irq->detach(*this);
        }

        void dispatch_rx(const rx_packet& packet) {
            astia::net::packet_view view{};

            view.first       = {packet.view.first.data, packet.view.first.length};
            view.second      = {packet.view.second.data, packet.view.second.length};
            view.length      = packet.view.length;
            view.wire_length = packet.view.wire_length;

            astia::net::netdev::dispatch_rx(view);
        }

        void publish_cursor(uint16_t cursor, bool dropped) {
            if (dropped)
                ++_rx_dropped;

            _registers.write16(register_offset::current_address,
                               astia::rtl8139::capr_for_cursor(cursor));
        }

        void drain_rx_irq() {
            const uint16_t hardware_cursor =
                static_cast<uint16_t>(_registers.read16(register_offset::current_buffer) &
                                      (astia::rtl8139::rx_ring_size - 1u));

            (void) astia::rtl8139::drain_rx(
                _rx_ring, hardware_cursor, astia::rtl8139::rx_drain_limit,
                [this](const rx_packet& packet) { dispatch_rx(packet); },
                [this](uint16_t cursor, bool dropped) {
                    publish_cursor(cursor, dropped);
                });
        }

        void drain_tx_irq() {
            astia::arch::interrupt_spinlock_guard guard(_process);

            for (uint32_t index = 0; index < astia::rtl8139::tx_descriptor_count;
                 ++index) {
                if (_tx_ring.state(index) != tx_slot_state::device)
                    continue;

                const uint32_t status = _registers.read32(offset_for(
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

        /// Called with `_process` held: stops the transmitter and aborts
        /// every descriptor the device may still be DMA-ing from.
        void quiesce_tx_locked() {
            _registers.write8(register_offset::command,
                              _registers.read8(register_offset::command) &
                                  ~astia::rtl8139::command_transmitter_enable);

            for (uint32_t index = 0; index < astia::rtl8139::tx_descriptor_count;
                 ++index) {
                const tx_request* request = _tx_ring.request(index);
                if (request == nullptr)
                    continue;

                if (_tx_ring.state(index) == tx_slot_state::device)
                    tx().abort_inflight(*request, -125);

                _tx_ring.release(index);
            }
        }

        static void quiesce_tx(void* context) {
            auto* self = static_cast<rtl8139*>(context);

            astia::arch::interrupt_spinlock_guard guard(self->_process);

            if (self->state() == device_state::detached)
                return;

            self->quiesce_tx_locked();
        }

        bool enable_dma(astia::hw::pci_device* device) {
            if (device == nullptr || !astia::hw::pci_enable_bus_master(device))
                return false;

            _pci        = device;
            _bus_master = true;

            return true;
        }

        bool disable_dma() {
            if (!_bus_master || _pci == nullptr)
                return true;

            if (!astia::hw::pci_disable_bus_master(_pci))
                return false;

            _bus_master = false;

            return true;
        }

        void stop_device() {
            if (!_registers.valid())
                return;

            _registers.write16(register_offset::interrupt_mask, 0);
            _registers.write8(register_offset::command, 0);
            (void) _registers.read8(register_offset::command);
        }

        void fail_attach() {
            stop_device();
            (void) disable_dma();
            _rx_ring_dma.release();
            (void) _bar.release();

            _registers = {};
            _pci       = nullptr;
            _irq       = nullptr;
            _tx_next   = 0;

            set_state(device_state::detached);
        }

        int attach(astia::hw::pci_device* device, astia::dev::irq* irq) {
            if (!pci_match(device) || state() != device_state::detached)
                return -19;

            _irq = irq;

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
                mac[i] = _registers.read8(offset_for(i));
            }

            set_kind(astia::net::link_kind::ethernet);
            set_mac(mac);
            set_mtu(1500);
            add_link_flags(astia::net::link_up);
            set_generation(_generation);
            tx().set_quiesce(&rtl8139::quiesce_tx, this);
            tx().set_kick(&rtl8139::kick_tx, this);

            set_state(request_irq() ? device_state::running
                                    : device_state::probed_no_irq);

            if (state() == device_state::probed_no_irq) {
                _registers.write16(register_offset::interrupt_mask, 0);
                rtl8139_irq::info("no irq source");
            }

            guard.committed = true;

            rtl8139_logs::info("probe ok");

            return 0;
        }

        public:
        void irq() override {
            interrupt();
        }

        static void kick_tx(void* context) {
            (void) static_cast<rtl8139*>(context)->service_tx();
        }

        int probe(const astia::hw::pci_device_info& info) {
            return attach(&info.mutable_device(), info.irq_handle());
        }

        int submit(const tx_request& request) {
            if ((state() != device_state::running &&
                 state() != device_state::probed_no_irq) ||
                request.data == nullptr || request.physical > UINT32_MAX ||
                request.length == 0 || request.length > astia::rtl8139::tx_max_frame ||
                request.reclaim == nullptr)
                return -22;

            return tx().submit(request);
        }

        unsigned service_tx() {
            astia::arch::interrupt_spinlock_guard guard(_process);

            unsigned submitted = 0;

            tx_request request{};

            // The device starts the descriptor at its own cursor and advances
            // on success; writing descriptors out of order stalls the queue.
            while (_tx_ring.state(_tx_next) == tx_slot_state::free &&
                   tx().dequeue(request)) {
                const unsigned slot_index = _tx_next;

                if (!_tx_ring.claim(slot_index, request))
                    break;

                _registers.write32(
                    offset_for(static_cast<uint16_t>(register_offset::tx_address0) +
                               slot_index * 4u),
                    request.physical);
                _registers.write32(
                    offset_for(static_cast<uint16_t>(register_offset::tx_status0) +
                               slot_index * 4u),
                    request.length);

                _tx_next = (_tx_next + 1u) % astia::rtl8139::tx_descriptor_count;

                ++submitted;
            }

            return submitted;
        }

        unsigned poll_completions() {
            astia::arch::interrupt_spinlock_guard guard(_process);

            return tx().poll();
        }

        void interrupt() {
            if (state() != device_state::running &&
                state() != device_state::probed_no_irq)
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

        int reset_process() {
            if (state() == device_state::detached)
                return -19;

            if (!release_irq())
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

                set_state(request_irq() ? device_state::running
                                        : device_state::probed_no_irq);

                if (state() == device_state::probed_no_irq) {
                    _registers.write16(register_offset::interrupt_mask, 0);
                    rtl8139_irq::info("no irq source");
                }

                tx().set_quiesce(&rtl8139::quiesce_tx, this);
                tx().set_kick(&rtl8139::kick_tx, this);
            }

            return 0;
        }

        int detach_process() {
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

                if (!release_irq())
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
                _irq       = nullptr;
                _registers = {};
                _tx_next   = 0;

                set_state(device_state::detached);
            }

            return 0;
        }

        int selftest() {
            // The interrupt source services TX asynchronously; detach this
            // controller so the selftest owns the queue it is inspecting.
            struct irq_guard {
                rtl8139* self;
                bool     detached;

                explicit irq_guard(rtl8139* value)
                    : self(value),
                      detached(value->_irq != nullptr && value->_irq->detach(*value)) {}

                ~irq_guard() {
                    if (detached)
                        (void) self->_irq->attach(*self);
                }
            } irq_guard_scope{this};

            // The selftest drives the public queue by hand; the production
            // kick would dequeue and program the device behind its back.
            struct kick_guard {
                rtl8139* self;

                ~kick_guard() {
                    self->tx().set_kick(&rtl8139::kick_tx, self);
                }
            } guard{this};

            tx().set_kick(nullptr, nullptr);

            uint8_t    byte = 0;
            tx_request request{};

            request.data    = &byte;
            request.length  = 1;
            request.reclaim = tx_selftest_reclaim;

            const int submitted = tx().submit(request);
            if (submitted != 0) {
                rtl8139_selftest::info("%s=%llu", "tx submit failed",
                                       static_cast<unsigned long long>(submitted));

                return 0;
            }

            tx_request active{};

            if (!tx().dequeue(active)) {
                rtl8139_selftest::info("tx dequeue failed");

                return 0;
            }

            if (!tx().complete(active, 0)) {
                rtl8139_selftest::info("tx complete failed");

                return 0;
            }

            if (tx().poll() != 1 || _tx_selftest_reclaimed != 1) {
                rtl8139_selftest::info("tx reclaim failed");

                return 0;
            }

            rtl8139_selftest::info("tx selftest ok");

            return 1;
        }

        void initialize() {
            _rx_ring.initialize();
            _tx_ring.initialize();

            _tx_next = 0;
        }

        astia::net::netdev* device() {
            return this;
        }
    };

    constexpr astia::u32 max_controllers = 8;

    // One slot per bound PCI function.  A detached controller stays in its
    // slot and is reused, so the pool is bounded and never freed.
    struct controller_slot {
        rtl8139*               controller = nullptr;
        astia::hw::pci_device* device     = nullptr;
    };

    controller_slot controller_slots[max_controllers];

    controller_slot* find_controller(astia::hw::pci_device* device) {
        for (controller_slot& slot : controller_slots) {
            if (slot.device == device)
                return &slot;
        }

        return nullptr;
    }

    controller_slot* free_controller_slot() {
        for (controller_slot& slot : controller_slots) {
            if (slot.device == nullptr)
                return &slot;
        }

        return nullptr;
    }
} // namespace

namespace astia::rtl8139 {
    int probe(const astia::hw::pci_device_info& info) {
        astia::hw::pci_device* device = &info.mutable_device();

        if (find_controller(device) != nullptr)
            return 0;

        controller_slot* slot = free_controller_slot();

        if (slot == nullptr)
            return -12;

        if (slot->controller == nullptr) {
            slot->controller = new ::rtl8139;

            if (slot->controller == nullptr)
                return -12;
        }

        if (slot->controller->probe(info) != 0)
            return -19;

        slot->device = device;

        return 0;
    }

    int detach(const astia::hw::pci_device_info& info) {
        controller_slot* slot = find_controller(&info.mutable_device());

        if (slot == nullptr)
            return 0;

        if (slot->controller->detach_process() != 0)
            return -16;

        slot->device = nullptr;

        return 0;
    }

    int selftest() {
        for (controller_slot& slot : controller_slots) {
            if (slot.controller != nullptr && slot.device != nullptr)
                return slot.controller->selftest();
        }

        return 0;
    }

    astia::net::netdev* netdev(const astia::hw::pci_device_info& info) {
        controller_slot* slot = find_controller(&info.mutable_device());

        return slot == nullptr ? nullptr : slot->controller->device();
    }
} // namespace astia::rtl8139
