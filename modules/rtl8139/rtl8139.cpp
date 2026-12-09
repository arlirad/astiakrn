#include <astia/acpi.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/name.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timer.hpp>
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
    using net_device = astia::net::netdev;
    using astia::rtl8139::bounded_spsc_queue;
    using astia::rtl8139::device_state;
    using astia::rtl8139::intx_claim;
    using astia::rtl8139::intx_ops;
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

    class rtl8139_controller final {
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
        astia::hw::pci_msix_route   _irq_route{};
        net_device                  _net_device{"rtl8139", this};
        astia::atomic<device_state> _state{device_state::detached};
        static constexpr unsigned   poll_interval_ms = 1;
#ifdef ASTIA_RTL8139_START_TEST
        static inline bool (*_reset_hook)() = nullptr;
#endif
#ifdef ASTIA_RTL8139_TEARDOWN_TEST
        static inline void (*_poll_hook)() = nullptr;
#endif

        bool                              _irq_active = false;
        intx_claim                        _intx;
        static inline rtl8139_controller* _intx_owner = nullptr;
        astia::atomic<bool>               _polling{false};
        uint64_t                          _generation = 1;
        astia::core::spinlock             _process{};
        unsigned                          _tx_selftest_reclaimed = 0;
        uint32_t                          _tx_next               = 0;
        uint32_t                          _rx_dropped            = 0;

        static void tx_selftest_reclaim(void* context, const tx_request*, int status) {
            auto* controller = static_cast<rtl8139_controller*>(context);

            if (controller != nullptr && status == 0)
                ++controller->_tx_selftest_reclaimed;
        }

        device_state state() const {
            return _state.load(astia::memory_order::acquire);
        }

        void set_state(device_state value) {
            _state.store(value, astia::memory_order::release);
        }

        /// True while polled service may touch the device.  Takes `_process`
        /// so the answer cannot change until the caller releases the lock; the
        /// teardown path publishes `stopping` under the same lock before it
        /// quiesces the timer.
        bool polling_allowed() {
            astia::arch::interrupt_spinlock_guard guard(_process);

            return state() == device_state::probed_no_irq;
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

        bool request_intx() {
            if (_pci == nullptr || _pci->interrupt_pin == 0)
                return false;

            astia::u8 line = _pci->interrupt_line;
            astia::u8 gsi  = 0;

            if (line == 0 || line == 0xff) {
                astia::acpi::pci_route route{};

                if (!astia::acpi::resolve_pci_route(_pci->bus, _pci->device,
                                                    _pci->function, _pci->interrupt_pin,
                                                    route))
                    return false;

                line = route.irq;
                gsi  = route.gsi;
            }
            else {
                if (line > 15)
                    return false;

                gsi = astia::acpi::gsi_for_irq(line);
            }

            if (line > 15)
                return false;

            if (!astia::arch::register_irq_handler(line, &rtl8139_controller::intx_entry,
                                                   &rtl8139_controller::intx_enter,
                                                   &rtl8139_controller::intx_leave, this))
                return false;

            if (!_intx.claim(line))
                return false;

            const uint16_t command = astia::hw::pci_read16(*_pci, 0x04);

            (void) astia::hw::pci_write16(*_pci, 0x04,
                                          static_cast<uint16_t>(command & ~(1u << 10)));

            const astia::u64 base = astia::acpi::ioapic_base();

            if (!astia::arch::route_gsi(line, base, gsi) ||
                !astia::arch::unmask_irq_handler(line)) {
                if (!_intx.release(intx_operations()))
                    return false;

                return false;
            }

            _intx_owner = this;

            return true;
        }

        static bool intx_enter(void* context) {
            const auto* self = static_cast<const rtl8139_controller*>(context);

            return self != nullptr && self->state() != device_state::detached;
        }

        static void intx_leave(void*) {}

        static void report_intx_deferred(astia::u8 line) {
            rtl8139_irq::info("%s=%llu", "intx unregister deferred",
                              static_cast<unsigned long long>(line));
        }

        static const intx_ops& intx_operations() {
            static constexpr intx_ops ops{&astia::arch::unregister_irq_handler,
                                          &astia::arch::mask_irq_handler,
                                          &rtl8139_controller::report_intx_deferred};

            return ops;
        }

        static void intx_entry() {
            if (_intx_owner != nullptr)
                _intx_owner->interrupt();
        }

        bool request_irq() {
            // Without a loader-provided RSDP there is no validated PCI
            // interrupt routing; route_gsi would only guess the QEMU fallback
            // address.  Keep the polling path in that case instead of
            // claiming an interrupt that never arrives.
            if (astia::acpi::rsdp() == 0)
                return request_msix();

            if (request_intx())
                return true;

            return request_msix();
        }

        bool request_msix() {
            if (_pci == nullptr || !_pci->interrupt.msix)
                return false;

            if (!astia::hw::pci_msix_request(_pci, irq_entry, this, &_irq_route))
                return false;

            if (!astia::hw::pci_msix_program(&_irq_route) ||
                !astia::hw::pci_msix_enable(&_irq_route) ||
                !astia::hw::pci_msix_unmask(&_irq_route)) {
                astia::hw::pci_msix_release(&_irq_route);

                _irq_route = {};

                return false;
            }

            _irq_active = true;

            return true;
        }

        void stop_polling() {
            _polling.store(false, astia::memory_order::release);

            // Ordering guarantee: quiesce_timer removes this controller's
            // queued entry and waits until a callback the timer core already
            // dequeued has returned.  Callers release the BAR and RX DMA (and
            // the module may unload) only after this returns, so the callback
            // never runs module code against unmapped state.
            (void) astia::core::detail::quiesce_timer(this);

            // A callback that raced with the stop may have re-armed before it
            // observed `stopping`; quiesce_timer removed that entry too.
            _polling.store(false, astia::memory_order::release);
        }

        void start_polling() {
            if (_polling.load(astia::memory_order::acquire) ||
                state() == device_state::detached || state() == device_state::stopping)
                return;

            const astia::u32 hz = astia::arch::timer_hz();
            if (hz == 0)
                return;

            astia::u64 ticks =
                (static_cast<astia::u64>(poll_interval_ms) * hz + 999) / 1000;
            if (ticks == 0)
                ticks = 1;

            if (astia::core::detail::arm_timer_callback(
                    this, &rtl8139_controller::poll_entry, ticks))
                _polling.store(true, astia::memory_order::release);
        }

        static void poll_entry(void* context) {
            auto* self = static_cast<rtl8139_controller*>(context);

            self->_polling.store(false, astia::memory_order::release);

            // Teardown publishes `stopping` under `_process` before it
            // quiesces the timer.  Observing it under the same lock means a
            // concurrent detach either waits for this callback (when it passed
            // the check first) or the callback returns without touching the
            // device (when teardown won).
            if (!self->polling_allowed())
                return;

#ifdef ASTIA_RTL8139_TEARDOWN_TEST
            if (_poll_hook != nullptr)
                _poll_hook();
#endif

            self->service_polled();

            if (self->polling_allowed())
                self->start_polling();
        }

        bool release_irq() {
            stop_polling();

            if (_intx.active()) {
                if (!_intx.release(intx_operations()))
                    return false;

                _intx_owner = nullptr;
            }

            if (!_irq_active)
                return true;

            astia::hw::pci_msix_disable(&_irq_route);
            astia::hw::pci_msix_release(&_irq_route);

            _irq_route  = {};
            _irq_active = false;

            return true;
        }

        void dispatch_rx(const rx_packet& packet) {
            astia::net::packet_view view{};

            view.first       = {packet.view.first.data, packet.view.first.length};
            view.second      = {packet.view.second.data, packet.view.second.length};
            view.length      = packet.view.length;
            view.wire_length = packet.view.wire_length;

            _net_device.dispatch_rx(view);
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

                if (_net_device.tx().complete(completed, result))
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
                    _net_device.tx().abort_inflight(*request, -125);

                _tx_ring.release(index);
            }
        }

        static void quiesce_tx(void* context) {
            auto* self = static_cast<rtl8139_controller*>(context);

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
            _tx_next   = 0;

            set_state(device_state::detached);
        }

        int attach(astia::hw::pci_device* device) {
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
                rtl8139_controller& owner;
                bool                committed = false;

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

            _net_device.set_kind(astia::net::link_kind::ethernet);
            _net_device.set_mac(mac);
            _net_device.set_mtu(1500);
            _net_device.add_link_flags(astia::net::link_up);
            _net_device.set_generation(_generation);
            _net_device.tx().set_quiesce(&rtl8139_controller::quiesce_tx, this);
            _net_device.tx().set_kick(&rtl8139_controller::kick_tx, this);

            set_state(request_irq() ? device_state::running
                                    : device_state::probed_no_irq);

            if (state() == device_state::probed_no_irq) {
                _registers.write16(register_offset::interrupt_mask, 0);
                rtl8139_irq::info("polling rx fallback");
                start_polling();
            }

            guard.committed = true;

            rtl8139_logs::info("probe ok");

            return 0;
        }

        public:
        static void irq_entry(void* context) {
            static_cast<rtl8139_controller*>(context)->interrupt();
        }

        static void kick_tx(void* context) {
            (void) static_cast<rtl8139_controller*>(context)->service_tx();
        }

        int probe(astia::hw::pci_device* device) {
            return attach(device);
        }

        int submit(const tx_request& request) {
            if ((state() != device_state::running &&
                 state() != device_state::probed_no_irq) ||
                request.data == nullptr || request.physical > UINT32_MAX ||
                request.length == 0 || request.length > astia::rtl8139::tx_max_frame ||
                request.reclaim == nullptr)
                return -22;

            return _net_device.tx().submit(request);
        }

        unsigned service_tx() {
            astia::arch::interrupt_spinlock_guard guard(_process);

            unsigned submitted = 0;

            tx_request request{};

            // The device starts the descriptor at its own cursor and advances
            // on success; writing descriptors out of order stalls the queue.
            while (_tx_ring.state(_tx_next) == tx_slot_state::free &&
                   _net_device.tx().dequeue(request)) {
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

            return _net_device.tx().poll();
        }

        /// Legacy/no-MSI path: the chip raises no usable ISR bits, so service
        /// RX and TX from the poll tick directly.
        void service_polled() {
            if (state() != device_state::probed_no_irq)
                return;

            drain_rx_irq();
            drain_tx_irq();
            (void) service_tx();
            (void) poll_completions();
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

            _net_device.tx().set_kick(nullptr, nullptr);
            _net_device.tx().reset();

            {
                astia::arch::interrupt_spinlock_guard guard(_process);

                _registers.write16(register_offset::interrupt_mask, 0);
                _registers.write8(register_offset::command, 0);

                ++_generation;

                if (_generation == 0)
                    _generation = 1;

                _net_device.set_generation(_generation);

                if (!reset_hardware() || !configure_hardware()) {
                    set_state(device_state::reset);

                    return -5;
                }

                set_state(request_irq() ? device_state::running
                                        : device_state::probed_no_irq);

                if (state() == device_state::probed_no_irq) {
                    _registers.write16(register_offset::interrupt_mask, 0);
                    start_polling();
                }

                _net_device.tx().set_quiesce(&rtl8139_controller::quiesce_tx, this);
                _net_device.tx().set_kick(&rtl8139_controller::kick_tx, this);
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
                    // a poll callback that starts now returns without touching
                    // either the controller or the queue.
                    set_state(device_state::stopping);

                    stop_device();

                    if (!disable_dma())
                        return -16;
                }

                if (!release_irq())
                    return -16;

                _net_device.tx().set_kick(nullptr, nullptr);
                _net_device.tx().reset();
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

        int selftest() {
            // The polling fallback services TX from its timer; pause it so the
            // selftest owns the queue it is inspecting.
            struct poll_guard {
                rtl8139_controller* self;

                explicit poll_guard(rtl8139_controller* value) : self(value) {
                    self->stop_polling();
                }

                ~poll_guard() {
                    if (self->state() == device_state::probed_no_irq)
                        self->start_polling();
                }
            } poll{this};

            // The selftest drives the public queue by hand; the production
            // kick would dequeue and program the device behind its back.
            struct kick_guard {
                rtl8139_controller* self;

                ~kick_guard() {
                    self->_net_device.tx().set_kick(&rtl8139_controller::kick_tx, self);
                }
            } guard{this};

            _net_device.tx().set_kick(nullptr, nullptr);

            uint8_t    byte = 0;
            tx_request request{};

            request.data    = &byte;
            request.length  = 1;
            request.reclaim = tx_selftest_reclaim;

            const int submitted = _net_device.tx().submit(request);
            if (submitted != 0) {
                rtl8139_selftest::info("%s=%llu", "tx submit failed",
                                       static_cast<unsigned long long>(submitted));

                return 0;
            }

            tx_request active{};

            if (!_net_device.tx().dequeue(active)) {
                rtl8139_selftest::info("tx dequeue failed");

                return 0;
            }

            if (!_net_device.tx().complete(active, 0)) {
                rtl8139_selftest::info("tx complete failed");

                return 0;
            }

            if (_net_device.tx().poll() != 1 || _tx_selftest_reclaimed != 1) {
                rtl8139_selftest::info("tx reclaim failed");

                return 0;
            }

            rtl8139_selftest::info("tx selftest ok");

            return 1;
        }

        void initialize() {
            _net_device.initialize("rtl8139", this);
            _rx_ring.initialize();
            _tx_ring.initialize();

            _tx_next = 0;
        }

        net_device* device() {
            return &_net_device;
        }
    };

    rtl8139_controller controller;
} // namespace

class rtl8139_driver final : public astia::hw::driver {
    public:
    const char* name() const override {
        return "rtl8139";
    }

    bool match(const astia::hw::device_info& info) const override {
        const auto* pci = astia::hw::pci_device_info::get(info);
        return pci != nullptr && astia::rtl8139::pci_match(&pci->device());
    }

    astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override {
        const auto* pci = astia::hw::pci_device_info::get(info);
        if (pci == nullptr)
            co_return -ENODEV;
        auto* stable = astia::hw::pci_devices().find(pci->device().bdf);
        if (stable == nullptr || controller.probe(stable) != 0)
            co_return -ENODEV;

        const auto generated =
            astia::core::name::get_network<astia::core::name::network::ethernet>();

        if (!generated) {
            if (controller.detach_process() != 0)
                co_return -EBUSY;

            co_return -ENOMEM;
        }

        controller.device()->set_name(generated.c_str());

        if (!astia::net::devices().register_device(*controller.device())) {
            if (controller.detach_process() != 0)
                co_return -EBUSY;

            co_return -ENODEV;
        }

        (void) co_await astia::net::bus::bind(*controller.device());

        co_return 0;
    }

    astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
        co_return 0;
    }

    astia::core::task<void> stop(const astia::hw::device_info&) override {
        co_return astia::error_t::enone;
    }

    astia::hw::product_handle publish(const astia::hw::device_info&) override {
        return {};
    }

    astia::core::task<void> remove(const astia::hw::device_info&) override {
        if (controller.detach_process() != 0) {
            rtl8139_logs::info("detach deferred: irq dispatch in flight");

            co_return astia::error_t::ebusy;
        }

        (void) co_await astia::net::bus::unbind(*controller.device());
        astia::net::devices().unregister_device(*controller.device());
        co_return astia::error_t::enone;
    }

    astia::core::task<bool> selftest() override {
        co_return controller.selftest() != 0;
    }
};

#if !defined(ASTIA_RTL8139_TEARDOWN_TEST) && !defined(ASTIA_RTL8139_START_TEST)
rtl8139_driver driver;

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::hw::drivers().register_driver(
        driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_msix | astia::hw::driver_resource_async) == 0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
#endif
