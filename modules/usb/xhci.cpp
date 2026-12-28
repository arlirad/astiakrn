#include "xhci.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/name.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timer.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/usb.hpp>
#include <astia/input/device.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/registry.hpp>
#include <astia/proc/thread.hpp>

#include "ecm.hpp"
#include "ehci.hpp"
#include "hid_keyboard.hpp"
#include "mmio_width.hpp"
#include "musb.hpp"
#include "ncm.hpp"
#include "ohci.hpp"
#include "rndis.hpp"
#include "uhci.hpp"
#include "usb_bus.hpp"

#include <new>

namespace astia::usb {
    hw::bus& usb_bus() {
        // A module-local static with a non-trivial destructor would register
        // atexit() and the loader rejects the unresolved symbol.  Keep the
        // node in module BSS and construct it once with placement new.
        alignas(hw::bus) static unsigned char storage[sizeof(hw::bus)];
        static hw::bus*                       value = nullptr;

        if (value == nullptr) {
            value = new (storage) hw::bus{"usb", hw::bus_kind::usb};

            if (value->parent() == nullptr)
                (void) di::current().resolve<hw::bus_topology>()->core.add_child(*value);
        }

        return *value;
    }
} // namespace astia::usb

namespace {
    // The module names itself; it is not part of the core context.  Protocol
    // setup and the keyboard each hang off it as subcontexts.
    using usb_logs   = astia::log::context<"usb">;
    using xhci_logs  = usb_logs::child<"xhci">;
    using net_logs   = usb_logs::child<"net">;
    using ncm_logs   = usb_logs::child<"ncm">;
    using rndis_logs = usb_logs::child<"rndis">;
    using ecm_logs   = usb_logs::child<"ecm">;
    using hid_logs   = usb_logs::child<"hid">;
    using test_logs  = usb_logs::child<"test">;

    template <typename context_type>
    void log_value(const char* label, astia::u64 value) {
        context_type::info("%s=%llu", label, static_cast<unsigned long long>(value));
    }
} // namespace

namespace astia::usb::xhci {
    bool pci_match(const astia::hw::pci_device* device);

    namespace {
#ifdef ASTIA_USB_TEST_BAR_MAP_FAILURE
        bool map_bar(astia::hw::pci_device&, astia::hw::pci_mmio_region&) {
            return false;
        }
#else
        bool map_bar(astia::hw::pci_device& device, astia::hw::pci_mmio_region& region) {
            return region.acquire(device, 0);
        }
#endif

        constexpr unsigned timeout_spins                = 4000000;
        constexpr unsigned command_ring_capacity        = 16;
        constexpr unsigned transfer_ring_capacity       = 64;
        constexpr unsigned event_capacity               = 32;
        constexpr unsigned software_event_capacity      = 64;
        constexpr unsigned endpoint_control             = 1;
        constexpr unsigned operational_run_stop         = 1u;
        constexpr unsigned operational_host_reset       = 1u << 1;
        constexpr unsigned operational_interrupt_enable = 1u << 2;
        constexpr unsigned status_halted                = 1u;
        constexpr unsigned status_controller_not_ready  = 1u << 11;
        constexpr unsigned port_connected               = 1u;
        constexpr unsigned port_enabled                 = 1u << 1;
        constexpr unsigned port_reset                   = 1u << 4;
        constexpr unsigned port_change_bits             = 0x00fe0000u;
        constexpr unsigned port_power                   = 1u << 9;
        constexpr unsigned interrupter_pending          = 1u;
        constexpr unsigned interrupter_enable           = 1u << 1;
        constexpr unsigned port_speed_shift             = 10;
        constexpr unsigned context_entries_shift        = 27;
        constexpr unsigned slot_speed_shift             = 20;
        constexpr unsigned slot_port_shift              = 16;
        constexpr unsigned endpoint_type_control        = 4u << 3;
        constexpr unsigned endpoint_type_bulk_out       = 2u << 3;
        constexpr unsigned endpoint_type_bulk_in        = 6u << 3;
        constexpr unsigned endpoint_type_interrupt_in   = 7u << 3;
        constexpr unsigned endpoint_error_count         = 3u << 1;
        constexpr unsigned address_bsr                  = 1u << 9;
        constexpr uint64_t dma_32bit_limit              = uint64_t{1} << 32;

        constexpr unsigned input_context_endpoint(unsigned endpoint_id) {
            return 1u << endpoint_id;
        }

        using dma = astia::mm::dma_buffer;

        struct erst_entry {
            astia::core::le<uint64_t> address{};
            astia::core::le<uint16_t> size{};
            astia::core::le<uint16_t> reserved{};
            astia::core::le<uint32_t> reserved2{};
        };

        static_assert(sizeof(erst_entry) == 16, "xHCI event ring segment layout");

        void memory_barrier() {
            astia::arch::cpu::full_fence();
        }

        void clear_bytes(void* address, unsigned length) {
            auto* bytes = static_cast<uint8_t*>(address);

            for (unsigned i = 0; i < length; ++i) {
                bytes[i] = 0;
            }
        }

        void store32(void* address, unsigned offset, uint32_t value) {
            astia::core::le<uint32_t> encoded(value);

            encoded.store(static_cast<uint8_t*>(address) + offset);
        }

        void store64(void* address, unsigned offset, uint64_t value) {
            astia::core::le<uint64_t> encoded(value);

            encoded.store(static_cast<uint8_t*>(address) + offset);
        }

        uint8_t completion_slot(const trb& event) {
            return static_cast<uint8_t>(event.control.get() >> 24);
        }

        completion_code completion(const trb& event) {
            return static_cast<completion_code>(event.status.get() >> 24);
        }

        uint32_t residual(const trb& event) {
            return event.status.get() & 0x00ffffffu;
        }

        class exclusive_scope {
            bool& active_;

            public:
            explicit exclusive_scope(bool& active) : active_(active) {
                active_ = true;
            }

            ~exclusive_scope() {
                active_ = false;
            }

            exclusive_scope(const exclusive_scope&)            = delete;
            exclusive_scope& operator=(const exclusive_scope&) = delete;
        };

        /// Which class driver is being asked to drive a USB function.  The
        /// enum travels through `usb_function::context`'s owner; the driver
        /// turns it back into the matching setup method.
        enum class function_protocol : astia::u8 {
            hid,
            rndis,
            ncm,
            ecm,
        };

        class controller final : public enumeration_transport, public function_host {
            astia::hw::pci_device*    pci_ = nullptr;
            mmio                      common_{};
            mmio                      doorbells_{};
            mmio                      runtime_{};
            capability_snapshot       capabilities_{};
            dma                       dcbaa_{};
            dma                       command_memory_{};
            dma                       event_memory_{};
            dma                       erst_memory_{};
            dma                       input_memory_{};
            dma                       device_context_{};
            dma                       scratchpad_memory_{};
            dma                       transfer_memory_{};
            dma                       interrupt_memory_{};
            static constexpr unsigned ncm_buffer_pages = 4;
            static constexpr uint32_t ncm_buffer_bytes =
                ncm_buffer_pages * static_cast<uint32_t>(astia::mm::page_size);
            static constexpr unsigned network_pages = 2 + ncm_buffer_pages * 2;

            dma                                                network_memory_{};
            control_transfer_engine<1, transfer_ring_capacity> control_{};
            interrupt_transfer_engine<1>                       interrupt_{};
            interrupt_transfer_engine<1>                       rndis_bulk_in_{};
            interrupt_transfer_engine<1>                       rndis_bulk_out_{};

            enumeration_engine enumerator_{*this};

            bool                       enumerating_     = false;
            unsigned                   command_enqueue_ = 0;
            bool                       command_cycle_   = true;
            unsigned                   event_dequeue_   = 0;
            bool                       event_cycle_     = true;
            astia::core::spinlock      event_lock_{};
            trb                        event_queue_[software_event_capacity]{};
            unsigned                   event_queue_head_ = 0;
            unsigned                   event_queue_tail_ = 0;
            uint64_t                   command_physical_ = 0;
            uint64_t                   event_physical_   = 0;
            uint8_t                    next_address_     = 1;
            uint8_t                    slot_             = 0;
            bool                       started_          = false;
            bool                       quarantined_      = false;
            astia::hw::pci_mmio_region bar_{};
            astia::hw::pci_msix_route  irq_route_{};
            astia::atomic<bool>        irq_active_{false};
            astia::atomic<unsigned>    irq_depth_{0};
            bool                       bus_master_changed_ = false;
            bool                       memory_changed_     = false;
            bool                       msix_modified_      = false;
            uint16_t                   original_command_   = 0;
            uint16_t                   original_msix_      = 0;

            astia::core::spinlock       keyboard_lock_{};
            astia::input::device_handle keyboard_input_{};

            static bool keyboard_input_put(void* context, astia::input::key_event event) {
                auto* self = static_cast<controller*>(context);

                return astia::input::submit(self->keyboard_input_, event);
            }

            static void keyboard_input_reset(void* context) {
                auto* self = static_cast<controller*>(context);

                astia::input::reset_device(self->keyboard_input_);
            }

            astia::input::event_sink keyboard_sink_{this, keyboard_input_put,
                                                    keyboard_input_reset};
            hid::boot_keyboard       keyboard_{};
            uint8_t                  keyboard_endpoint_id_     = 0;
            uint16_t                 keyboard_packet_size_     = 0;
            uint64_t                 keyboard_ring_physical_   = 0;
            uint64_t                 keyboard_buffer_physical_ = 0;
            unsigned                 keyboard_enqueue_         = 0;
            bool                     keyboard_cycle_           = true;
            transfer_handle          keyboard_transfer_{};
            bool                     keyboard_active_           = false;
            bool                     keyboard_transfer_pending_ = false;
            bool                     keyboard_polling_          = false;
            astia::mm::shptr<astia::hw::usb_device>   usb_node_{};
            astia::mm::shptr<astia::hw::usb_function> function_node_{};
            astia::hw::device_handle                  active_function_{};

            astia::core::spinlock  rndis_lock_{};
            astia::net::netdev     rndis_device_{"rndis", this};
            const interface_model* rndis_control_interface_ = nullptr;
            const interface_model* rndis_data_interface_    = nullptr;
            uint8_t                rndis_bulk_in_id_        = 0;
            uint16_t               ncm_tx_sequence_         = 0;
            uint16_t               ncm_out_divisor_         = 4;
            uint16_t               ncm_out_remainder_       = 0;
            uint16_t               ncm_out_alignment_       = 4;
            uint16_t               ncm_out_datagrams_       = 40;
            uint8_t                ncm_host_mac_[6]         = {0x02, 0, 0, 0, 0, 1};

            struct rx_slot {
                uint16_t length = 0;
                uint8_t  data[2048]{};
            };

            static constexpr unsigned rx_queue_capacity = 16;
            rx_slot                   rx_slots_[rx_queue_capacity]{};
            unsigned                  rx_head_                      = 0;
            unsigned                  rx_tail_                      = 0;
            static constexpr unsigned rndis_ring_capacity           = 16;
            unsigned                  rndis_in_enqueue_             = 0;
            unsigned                  rndis_out_enqueue_            = 0;
            bool                      rndis_in_cycle_               = true;
            bool                      rndis_out_cycle_              = true;
            uint8_t                   rndis_bulk_out_id_            = 0;
            uint16_t                  rndis_bulk_in_packet_         = 0;
            uint16_t                  rndis_bulk_out_packet_        = 0;
            uint64_t                  rndis_bulk_in_ring_physical_  = 0;
            uint64_t                  rndis_bulk_out_ring_physical_ = 0;
            uint64_t                  rndis_tx_buffer_physical_     = 0;
            uint64_t                  rndis_rx_buffer_physical_     = 0;
            uint8_t*                  rndis_tx_buffer_              = nullptr;
            uint8_t*                  rndis_rx_buffer_              = nullptr;
            transfer_handle           rndis_bulk_in_transfer_{};
            transfer_handle           rndis_bulk_out_transfer_{};
            astia::net::tx_request    rndis_active_tx_{};
            bool                      rndis_bulk_in_pending_  = false;
            bool                      rndis_bulk_out_pending_ = false;
            bool                      rndis_rx_owned_         = false;
            bool                      rndis_ready_            = false;
            bool                      rndis_registered_       = false;
            bool                      rndis_polling_          = false;
            uint32_t                  rndis_request_id_       = 1;
            bool                      ncm_mode_               = false;
            bool                      ecm_mode_               = false;
            uint32_t                  ncm_in_max_             = 0;
            uint32_t                  ncm_out_max_            = 0;
            uint16_t                  ncm_control_interface_  = 0;
            uint16_t                  ncm_data_interface_     = 0;

            enum class active_kind : uint8_t {
                none,
                keyboard,
                network,
            };

            astia::core::spinlock hotplug_lock_{};
            astia::atomic<bool>   hotplug_running_{false};
            astia::atomic<bool>   hotplug_exited_{false};
            astia::atomic<bool>   port_change_pending_{false};

            // Bottom half: a single coroutine parked on `service_notify_`.
            // The MSI-X handler, the TX kick and the poll timer only publish
            // a work epoch; the scheduler's resume queue then runs the pass
            // from task context, never from the interrupt itself.
            astia::core::completion<astia::u32> service_notify_{};
            astia::atomic<astia::u32>           service_epoch_{0};
            astia::atomic<astia::u32>           service_consumed_{0};
            astia::atomic<bool>                 service_running_{false};
            astia::atomic<bool>                 service_exited_{false};
            // Declared after `service_notify_` so the frame detaches from the
            // completion before the completion itself is destroyed.
            astia::core::task<void> service_task_{};
            bool                    hotplug_started_ = false;
            bool                    service_started_ = false;
            device_model            active_device_{};
            uint8_t                 active_port_        = 0;
            active_kind             active_device_kind_ = active_kind::none;
            uint64_t                ports_tried_[4]{};
            uint8_t                 port_attempts_[256]{};

            // `device_model` is ~100 KiB; a value-initialised temporary would
            // be materialised on the stack of a 64 KiB kernel thread.
            static void reset_device(device_model& device) {
                // The model is a fixed-layout descriptor tree: zeroing it is
                // the reset.  The cast keeps GCC's -Wclass-memaccess quiet
                // about the non-trivial (default-member-initialised) type.
                __builtin_memset(static_cast<void*>(&device), 0, sizeof(device));
            }

            bool port_tried(uint8_t port) const {
                return ((ports_tried_[port / 64] >> (port % 64)) & 1) != 0;
            }

            void mark_port_tried(uint8_t port) {
                ports_tried_[port / 64] |= uint64_t{1} << (port % 64);
            }

            void clear_port_tried(uint8_t port) {
                ports_tried_[port / 64] &= ~(uint64_t{1} << (port % 64));
                port_attempts_[port] = 0;
            }

            void clear_ports_tried() {
                for (uint64_t& value : ports_tried_) {
                    value = 0;
                }

                for (uint8_t& value : port_attempts_) {
                    value = 0;
                }
            }

            static void delay_ms(unsigned milliseconds) {
                const astia::u32 hz = astia::arch::timer_hz();
                if (hz == 0)
                    return;

                const astia::u64 ticks =
                    (static_cast<astia::u64>(hz) * milliseconds + 999) / 1000;
                const astia::u64 deadline =
                    astia::arch::timer_ticks() + (ticks == 0 ? 1 : ticks);

                while (astia::arch::timer_ticks() < deadline) {
                    astia::arch::cpu::relax();
                }
            }

            template <typename T>
            static void drive(astia::core::task<T> task) {
                unsigned spins = 0;

                while (!task.done() && task.resume() && ++spins < 1000000) {
                }
            }

            void detach_network() {
                deactivate_rndis();

                if (rndis_registered_) {
                    drive(astia::net::bus::unbind(rndis_device_));
                    unregister_rndis();
                }

                rndis_control_interface_ = nullptr;
                rndis_data_interface_    = nullptr;
                ncm_mode_                = false;
                ecm_mode_                = false;
            }

            void detach_active() {
                uint8_t port = 0;

                {
                    astia::arch::interrupt_spinlock_guard guard(hotplug_lock_);

                    port = active_port_;
                }

                if (port == 0)
                    return;

                // A bound class driver owns the function teardown through its
                // remove(); only the fallback path has to clean up directly.
                if (!active_function_.valid()) {
                    detach_network();
                    deactivate_keyboard();
                }

                detach_function();

                if (slot_ != 0) {
                    (void) release_slot(slot_);

                    slot_ = 0;
                }

                {
                    astia::arch::interrupt_spinlock_guard guard(hotplug_lock_);

                    active_port_        = 0;
                    active_device_kind_ = active_kind::none;
                }

                reset_device(active_device_);

                log_value<xhci_logs>("hotplug detached", port);
            }

            // Kept out of line: the hotplug worker runs on a 64 KiB
            // kernel stack and only the scan path needs to be small.
            [[gnu::noinline]] bool attach_port(uint8_t port) {
                log_value<xhci_logs>("hotplug attach", port);

                if (!enumerate(port, active_device_)) {
                    log_value<xhci_logs>("hotplug enumeration failed", port);

                    return false;
                }

                for (unsigned index = 0;
                     index < active_device_.configurations[0].interface_descriptors;
                     ++index) {
                    const interface_model& interface =
                        active_device_.configurations[0].interfaces[index];

                    const uint64_t descriptor =
                        static_cast<uint64_t>(interface.interface_class) |
                        (static_cast<uint64_t>(interface.interface_subclass) << 8) |
                        (static_cast<uint64_t>(interface.interface_protocol) << 16) |
                        (static_cast<uint64_t>(interface.alternate) << 24) |
                        (static_cast<uint64_t>(interface.endpoint_count) << 32);

                    log_value<xhci_logs>("interface class/subclass/protocol", descriptor);
                }

                {
                    const auto& configuration = active_device_.configurations[0];

                    const unsigned dump = configuration.total_length < 128
                                              ? configuration.total_length
                                              : 128;

                    for (unsigned offset = 0; offset + 8 <= dump; offset += 8) {
                        uint64_t value = 0;

                        __builtin_memcpy(&value,
                                         enumerator_.configuration_bytes() + offset,
                                         sizeof value);
                        log_value<xhci_logs>("configuration bytes", value);
                    }
                }

                astia::hw::usb_function_kind kind = astia::hw::usb_function_kind::network;
                function_protocol            protocol = function_protocol::hid;

                if (has_boot_keyboard(active_device_)) {
                    kind = astia::hw::usb_function_kind::hid;
                }
                else if (!detect_network_protocol(active_device_, protocol)) {
                    net_logs::info("network function unsupported");

                    if (slot_ != 0) {
                        (void) release_slot(slot_);

                        slot_ = 0;
                    }

                    reset_device(active_device_);

                    return false;
                }

                if (!publish_function(port, kind, protocol)) {
                    xhci_logs::info("usb bus attach unavailable");

                    if (slot_ != 0) {
                        (void) release_slot(slot_);

                        slot_ = 0;
                    }

                    reset_device(active_device_);

                    return false;
                }

                if (!bind_function()) {
                    xhci_logs::info("no class driver bound");
                    detach_function();

                    if (slot_ != 0) {
                        (void) release_slot(slot_);

                        slot_ = 0;
                    }

                    reset_device(active_device_);

                    return false;
                }

                {
                    astia::arch::interrupt_spinlock_guard guard(hotplug_lock_);

                    active_port_        = port;
                    active_device_kind_ = kind == astia::hw::usb_function_kind::hid
                                              ? active_kind::keyboard
                                              : active_kind::network;
                }

                return true;
            }

            // CONNECT/DISCONNECT and the other port change bits are RW1C.  A
            // latched change suppresses the next event for that port, so the
            // scan must write them back after it has read the state.  PP is
            // RW, so it has to be carried over to keep the port powered.
            void acknowledge_port_change(unsigned offset, uint32_t status) {
                const uint32_t changes = status & port_change_bits;
                if (changes == 0)
                    return;

                common_.write<uint32_t>(offset, changes | (status & port_power));
            }

            void service_hotplug() {
                if (!started_ || quarantined_)
                    return;

                // Keep the ring moving even when nobody else polls it; this
                // is what re-arms the interrupter after an event burst.
                service_events();

                uint8_t active = 0;

                {
                    astia::arch::interrupt_spinlock_guard guard(hotplug_lock_);

                    active = active_port_;
                }

                if (active != 0) {
                    const unsigned offset = operational(0x400 + (active - 1) * 0x10);

                    const uint32_t status = common_.read<uint32_t>(offset);

                    acknowledge_port_change(offset, status);

                    if ((status & port_connected) == 0) {
                        log_value<xhci_logs>("hotplug disconnect", active);
                        log_value<xhci_logs>("hotplug disconnect status", status);
                        detach_active();
                    }

                    return;
                }

                for (uint8_t port = 1; port <= capabilities_.max_ports; ++port) {
                    const unsigned offset = operational(0x400 + (port - 1) * 0x10);

                    const uint32_t status = common_.read<uint32_t>(offset);

                    acknowledge_port_change(offset, status);

                    if ((status & port_connected) == 0) {
                        clear_port_tried(port);
                        continue;
                    }

                    if (port_tried(port))
                        continue;

                    if (port_attempts_[port] >= 1) {
                        mark_port_tried(port);
                        log_value<xhci_logs>("hotplug port unsupported", port);
                        continue;
                    }

                    ++port_attempts_[port];

                    if (attach_port(port))
                        return;

                    // A device that enumerated but exposed no supported
                    // interface must not be re-reset in a loop: that makes
                    // the phone tear its tethering interface down again.
                    // Wait for a disconnect/reconnect to retry.
                    mark_port_tried(port);
                    log_value<xhci_logs>("hotplug port unsupported", port);
                }
            }

            void service_rx_queue() {
                while (true) {
                    rx_slot* slot = nullptr;

                    {
                        astia::arch::interrupt_spinlock_guard guard(rndis_lock_);

                        if (!rndis_ready_ || rx_tail_ == rx_head_)
                            return;

                        slot     = &rx_slots_[rx_tail_];
                        rx_tail_ = (rx_tail_ + 1) % rx_queue_capacity;
                    }

                    astia::net::packet_view packet{};

                    packet.first = astia::span<const astia::u8>(slot->data, slot->length);
                    packet.length      = slot->length;
                    packet.wire_length = slot->length;
                    packet.owner       = nullptr;
                    packet.recycle     = nullptr;

                    rndis_device_.dispatch_rx(packet);
                }
            }

            /// Publish one unit of bottom-half work.  Safe from the MSI-X
            /// handler, the poll timer and task context: the epoch keeps the
            /// information even when the completion is momentarily not
            /// awaitable, and the completion hands the parked coroutine to
            /// the scheduler's resume queue exactly once per suspension.
            void service_kick() {
                const astia::u32 epoch =
                    service_epoch_.fetch_add(1, astia::memory_order::acq_rel) + 1;

                (void) service_notify_.complete_deferred(epoch);
            }

            void service_pass() {
                {
                    astia::arch::interrupt_spinlock_guard guard(rndis_lock_);

                    if (started_ && !quarantined_ && rndis_ready_)
                        service_rndis_locked();
                }

                service_rx_queue();
            }

            /// Bottom-half loop.  The pass runs from the scheduler's
            /// deferred-resume drain, so no worker thread spins for the
            /// controller and the network stack never runs from the
            /// interrupt itself.
            static astia::core::task<void> service_loop(controller* self) {
                while (true) {
                    const astia::u32 epoch =
                        self->service_epoch_.load(astia::memory_order::acquire);

                    self->service_consumed_.store(epoch, astia::memory_order::release);

                    self->service_pass();

                    if (!self->service_running_.load(astia::memory_order::acquire))
                        break;

                    // Rearm before sampling the epoch: a kick that lands in
                    // between still bumps the epoch, so the loop cannot park
                    // while work is outstanding.
                    (void) self->service_notify_.rearm();

                    if (self->service_epoch_.load(astia::memory_order::acquire) != epoch)
                        continue;

                    (void) co_await self->service_notify_;
                }

                self->service_exited_.store(true, astia::memory_order::release);

                co_return astia::error_t::enone;
            }

            bool start_service() {
                if (service_started_)
                    return true;

                service_exited_.store(false, astia::memory_order::release);
                service_running_.store(true, astia::memory_order::release);

                service_task_ = service_loop(this);

                if (!service_task_.valid()) {
                    service_running_.store(false, astia::memory_order::release);
                    service_exited_.store(true, astia::memory_order::release);

                    return false;
                }

                // Runs the initial pass, then parks on the completion.
                service_task_.resume();

                service_started_ = true;

                return true;
            }

            void stop_service() {
                service_running_.store(false, astia::memory_order::release);

                if (!service_started_)
                    return;

                service_kick();

                while (!service_exited_.load(astia::memory_order::acquire)) {
                    astia::proc::yield();
                }

                service_task_.reset();

                service_started_ = false;
            }

            static void hotplug_entry(void* context) {
                auto* self = static_cast<controller*>(context);

                const astia::u32 hz = astia::arch::timer_hz();
                astia::u64 ticks    = hz == 0 ? 1 : (static_cast<astia::u64>(hz) + 3) / 4;

                if (ticks == 0)
                    ticks = 1;

                while (self->hotplug_running_.load(astia::memory_order::acquire)) {
                    // Consume the notification before the scan so a change
                    // that lands during it stays pending for the next pass.
                    self->port_change_pending_.store(false, astia::memory_order::release);

                    self->service_hotplug();

                    const astia::u64 deadline = astia::arch::timer_ticks() + ticks;

                    while (
                        self->hotplug_running_.load(astia::memory_order::acquire) &&
                        !self->port_change_pending_.load(astia::memory_order::acquire) &&
                        astia::arch::timer_ticks() < deadline) {
                        astia::proc::yield();
                    }
                }

                self->hotplug_exited_.store(true, astia::memory_order::release);
            }

            void stop_hotplug() {
                hotplug_running_.store(false, astia::memory_order::release);

                if (!hotplug_started_)
                    return;

                while (!hotplug_exited_.load(astia::memory_order::acquire)) {
                    astia::proc::yield();
                }

                hotplug_started_ = false;
            }

            void abandon_dma() {
                interrupt_memory_.abandon();
                network_memory_.abandon();
                scratchpad_memory_.abandon();
                transfer_memory_.abandon();
                device_context_.abandon();
                input_memory_.abandon();
                erst_memory_.abandon();
                event_memory_.abandon();
                command_memory_.abandon();
                dcbaa_.abandon();
            }

            void rollback_pci() {
                if (msix_modified_) {
                    (void) astia::hw::pci_restore_msix(pci_, original_msix_);

                    msix_modified_ = false;
                }

                if (bar_)
                    (void) bar_.release();

                if (bus_master_changed_) {
                    (void) astia::hw::pci_disable_bus_master(pci_);

                    bus_master_changed_ = false;
                }

                if (memory_changed_) {
                    const uint16_t command = astia::hw::pci_read16(pci_, 0x04);

                    (void) astia::hw::pci_write16(
                        pci_, 0x04, static_cast<uint16_t>(command & ~(1u << 1)));

                    memory_changed_ = false;
                }
            }

            uint32_t operational(unsigned offset) const {
                return static_cast<uint32_t>(capabilities_.capability_length) + offset;
            }

            bool wait_status(uint32_t mask, uint32_t expected) const {
                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((common_.read<uint32_t>(operational(4)) & mask) == expected)
                        return true;

                    astia::arch::cpu::relax();
                }

                return false;
            }

            bool reset() {
                uint32_t command = common_.read<uint32_t>(operational(0));

                command &= ~operational_run_stop;

                common_.write<uint32_t>(operational(0), command);

                if (!wait_status(status_halted, status_halted))
                    return false;

                common_.write<uint32_t>(operational(0), operational_host_reset);

                if (!wait_status(operational_host_reset, 0) ||
                    !wait_status(status_controller_not_ready, 0))
                    return false;

                return true;
            }

            bool allocation_below(uint64_t physical_limit) const {
                if (physical_limit == dma::no_physical_limit)
                    return true;

                return dcbaa_.physical() + astia::mm::page_size <= physical_limit &&
                       command_memory_.physical() + astia::mm::page_size <=
                           physical_limit &&
                       event_memory_.physical() + astia::mm::page_size <=
                           physical_limit &&
                       erst_memory_.physical() + astia::mm::page_size <= physical_limit &&
                       input_memory_.physical() + astia::mm::page_size <=
                           physical_limit &&
                       device_context_.physical() + astia::mm::page_size <=
                           physical_limit &&
                       (capabilities_.max_scratchpad_buffers == 0 ||
                        (scratchpad_memory_.physical() +
                         astia::mm::page_size *
                             (static_cast<uint64_t>(
                                  capabilities_.max_scratchpad_buffers) +
                              1)) <= physical_limit) &&
                       transfer_memory_.physical() + astia::mm::page_size * 2 <=
                           physical_limit &&
                       interrupt_memory_.physical() + astia::mm::page_size * 2 <=
                           physical_limit &&
                       network_memory_.physical() +
                               astia::mm::page_size * network_pages <=
                           physical_limit;
            }

            bool allocate_memory(uint64_t physical_limit) {
                if (!dcbaa_.allocate(1, true, physical_limit) ||
                    !command_memory_.allocate(1, true, physical_limit) ||
                    !event_memory_.allocate(1, true, physical_limit) ||
                    !erst_memory_.allocate(1, true, physical_limit) ||
                    !input_memory_.allocate(1, true, physical_limit) ||
                    !device_context_.allocate(1, true, physical_limit) ||
                    (capabilities_.max_scratchpad_buffers != 0 &&
                     !scratchpad_memory_.allocate(
                         static_cast<unsigned>(capabilities_.max_scratchpad_buffers) + 1,
                         true, physical_limit)) ||
                    !transfer_memory_.allocate(2, true, physical_limit) ||
                    !interrupt_memory_.allocate(2, true, physical_limit) ||
                    !network_memory_.allocate(network_pages, true, physical_limit) ||
                    !allocation_below(physical_limit))
                    return false;

                clear_bytes(dcbaa_.data(), astia::mm::page_size);
                clear_bytes(command_memory_.data(), astia::mm::page_size);
                clear_bytes(event_memory_.data(), astia::mm::page_size);
                clear_bytes(erst_memory_.data(), astia::mm::page_size);
                clear_bytes(input_memory_.data(), astia::mm::page_size);
                clear_bytes(device_context_.data(), astia::mm::page_size);

                if (scratchpad_memory_) {
                    clear_bytes(
                        scratchpad_memory_.data(),
                        astia::mm::page_size *
                            (static_cast<unsigned>(capabilities_.max_scratchpad_buffers) +
                             1));

                    auto* scratchpad_array =
                        static_cast<uint8_t*>(scratchpad_memory_.data());

                    for (unsigned index = 0; index < capabilities_.max_scratchpad_buffers;
                         ++index) {
                        store64(scratchpad_array, index * sizeof(uint64_t),
                                scratchpad_memory_.physical() +
                                    astia::mm::page_size * (index + 1));
                    }

                    store64(dcbaa_.data(), 0, scratchpad_memory_.physical());
                }

                clear_bytes(transfer_memory_.data(), astia::mm::page_size * 2);
                clear_bytes(interrupt_memory_.data(), astia::mm::page_size * 2);
                clear_bytes(network_memory_.data(), astia::mm::page_size * network_pages);

                command_physical_ = command_memory_.physical();
                event_physical_   = event_memory_.physical();

                keyboard_ring_physical_ = interrupt_memory_.physical();
                keyboard_buffer_physical_ =
                    interrupt_memory_.physical() + astia::mm::page_size;

                rndis_bulk_out_ring_physical_ = network_memory_.physical();
                rndis_bulk_in_ring_physical_ =
                    network_memory_.physical() + astia::mm::page_size;
                rndis_tx_buffer_physical_ =
                    network_memory_.physical() + astia::mm::page_size * 2;
                rndis_rx_buffer_physical_ = network_memory_.physical() +
                                            astia::mm::page_size * 2 + ncm_buffer_bytes;
                rndis_tx_buffer_ = static_cast<uint8_t*>(network_memory_.data()) +
                                   astia::mm::page_size * 2;
                rndis_rx_buffer_ = static_cast<uint8_t*>(network_memory_.data()) +
                                   astia::mm::page_size * 2 + ncm_buffer_bytes;

                auto* interrupt_ring = static_cast<trb*>(interrupt_memory_.data());

                interrupt_ring[transfer_ring_capacity - 1] =
                    make_link_trb(keyboard_ring_physical_, true);

                auto* command = static_cast<trb*>(command_memory_.data());

                command[command_ring_capacity - 1] =
                    make_link_trb(command_physical_, true);

                auto* erst = static_cast<erst_entry*>(erst_memory_.data());

                erst[0].address = event_physical_;
                erst[0].size    = event_capacity;

                control_.initialize_ring(transfer_memory_.data(),
                                         transfer_memory_.physical());

                return true;
            }

            void advance_command() {
                ++command_enqueue_;

                if (command_enqueue_ != command_ring_capacity - 1)
                    return;

                auto* command = static_cast<trb*>(command_memory_.data());

                command[command_enqueue_] =
                    make_link_trb(command_physical_, command_cycle_);
                command_cycle_   = !command_cycle_;
                command_enqueue_ = 0;
            }

            bool enqueue_command(uint8_t slot, uint64_t parameter, uint32_t control,
                                 uint64_t& address) {
                auto* command = static_cast<trb*>(command_memory_.data());

                address = command_physical_ + command_enqueue_ * sizeof(trb);
                command[command_enqueue_]           = {};
                command[command_enqueue_].parameter = parameter;
                command[command_enqueue_].control =
                    control | command_slot_bits(slot) | (command_cycle_ ? trb_cycle : 0u);

                advance_command();
                memory_barrier();
                doorbells_.write<uint32_t>(0, 0);

                return true;
            }

            static trb_type event_kind(const trb& event) {
                return static_cast<trb_type>((event.control.get() >> 10) & 0x3fu);
            }

            // Runs with event_lock_ held.
            bool dequeue_hardware_event(trb& result) {
                auto* events = static_cast<volatile trb*>(event_memory_.data());

                memory_barrier();

                const volatile trb& event = events[event_dequeue_];

                if ((event.control.get() & trb_cycle) != (event_cycle_ ? trb_cycle : 0u))
                    return false;

                result.parameter = event.parameter.get();
                result.status    = event.status.get();
                result.control   = event.control.get();

                ++event_dequeue_;

                if (event_dequeue_ == event_capacity) {
                    event_dequeue_ = 0;
                    event_cycle_   = !event_cycle_;
                }

                // EHB acknowledges the events consumed so far and re-arms
                // interrupt delivery for this interrupter.
                runtime_.write<uint64_t>(
                    0x18, (event_physical_ + event_dequeue_ * sizeof(trb)) |
                              (uint64_t{1} << 3));

                return true;
            }

            // Runs with event_lock_ held.  Port status change events are
            // consumed here: the port worker re-reads PORTSC, so only the
            // hint that a port changed has to survive.
            bool take_hardware_event(trb& result) {
                for (unsigned spin = 0; spin < event_capacity; ++spin) {
                    trb event{};

                    if (!dequeue_hardware_event(event))
                        return false;

                    if (event_kind(event) == trb_type::port_status_change_event) {
                        port_change_pending_.store(true, astia::memory_order::release);

                        continue;
                    }

                    result = event;

                    return true;
                }

                return false;
            }

            // Runs with event_lock_ held.
            bool pop_queued_event(trb& result) {
                if (event_queue_head_ == event_queue_tail_)
                    return false;

                result            = event_queue_[event_queue_head_];
                event_queue_head_ = (event_queue_head_ + 1) % software_event_capacity;

                return true;
            }

            bool next_event(trb& result) {
                astia::arch::interrupt_spinlock_guard guard(event_lock_);

                return pop_queued_event(result) || take_hardware_event(result);
            }

            // Runs with event_lock_ held.  Moves hardware events into the
            // software queue so a completion raised between two polls is not
            // lost and the event ring keeps draining while consumers sleep.
            void drain_events() {
                for (unsigned spin = 0; spin < event_capacity; ++spin) {
                    if ((event_queue_tail_ + 1) % software_event_capacity ==
                        event_queue_head_)
                        return;

                    trb event{};

                    if (!take_hardware_event(event))
                        return;

                    event_queue_[event_queue_tail_] = event;
                    event_queue_tail_ = (event_queue_tail_ + 1) % software_event_capacity;
                }
            }

            // Thread-context counterpart of the handler: consume whatever is
            // already in the ring and acknowledge the interrupter.  Without
            // this an event burst can leave EHB set with IP pending, which
            // suppresses every later MSI until something consumes the ring.
            void service_events() {
                astia::arch::interrupt_spinlock_guard guard(event_lock_);

                drain_events();

                if (!irq_active_.load(astia::memory_order::acquire) || !runtime_.mapped())
                    return;

                // Always re-arm: the controller sets EHB on every event
                // write, including suppressed ones, and only an ERDP write
                // clears it.  Draining nothing would leave it latched.
                runtime_.write<uint64_t>(
                    0x18, (event_physical_ + event_dequeue_ * sizeof(trb)) |
                              (uint64_t{1} << 3));

                const uint32_t iman = runtime_.read<uint32_t>(0x00);

                runtime_.write<uint32_t>(0x00,
                                         iman | interrupter_pending | interrupter_enable);
            }

            static void irq_entry(void* context) {
                static_cast<controller*>(context)->interrupt();
            }

            void interrupt() {
                if (!irq_active_.load(astia::memory_order::acquire))
                    return;

                irq_depth_.fetch_add(1, astia::memory_order::acq_rel);

                {
                    astia::arch::interrupt_spinlock_guard guard(event_lock_);

                    // Acknowledge the interrupter first, so an event that
                    // lands during the drain raises a fresh interrupt instead
                    // of being folded into this one.
                    const uint32_t iman = runtime_.read<uint32_t>(0x00);

                    runtime_.write<uint32_t>(0x00, iman | interrupter_pending |
                                                       interrupter_enable);

                    drain_events();
                }

                // Publishes the bottom half outside `event_lock_`: the
                // fallback path inside complete_deferred() may resume the
                // coroutine inline, and the pass must not run under the
                // event-ring lock.
                service_kick();

                irq_depth_.fetch_sub(1, astia::memory_order::release);
            }

            bool request_irq() {
                if (pci_ == nullptr || !pci_->interrupt.msix)
                    return false;

                if (!astia::hw::pci_msix_request(pci_, irq_entry, this, &irq_route_))
                    return false;

                if (!astia::hw::pci_msix_program(&irq_route_) ||
                    !astia::hw::pci_msix_enable(&irq_route_)) {
                    (void) astia::hw::pci_msix_release(&irq_route_);

                    return false;
                }

                // The route owns the MSI-X control state from here on;
                // rollback must not restore firmware's unprogrammed vectors.
                msix_modified_ = false;

                // Publish ownership before the vector is unmasked: the
                // handler must never dismiss an interrupt it does not own.
                irq_active_.store(true, astia::memory_order::release);

                if (!astia::hw::pci_msix_unmask(&irq_route_)) {
                    irq_active_.store(false, astia::memory_order::release);
                    (void) astia::hw::pci_msix_disable(&irq_route_);
                    (void) astia::hw::pci_msix_release(&irq_route_);

                    return false;
                }

                log_value<xhci_logs>(
                    "msi-x control",
                    astia::hw::pci_read16(
                        *pci_, static_cast<uint16_t>(pci_->interrupt.capability + 2)));

                return true;
            }

            void release_irq() {
                if (!irq_active_.load(astia::memory_order::acquire))
                    return;

                irq_active_.store(false, astia::memory_order::release);

                (void) astia::hw::pci_msix_disable(&irq_route_);
                (void) astia::hw::pci_msix_release(&irq_route_);

                // Wait out a handler that already passed the irq_active_
                // check before the BAR or its DMA is torn down.
                while (irq_depth_.load(astia::memory_order::acquire) != 0) {
                    astia::arch::cpu::relax();
                }
            }

            void enable_interrupter() {
                if (!runtime_.mapped())
                    return;

                // Leave IP alone: a pending event must deliver an interrupt
                // now instead of being silently acknowledged here.
                const uint32_t iman = runtime_.read<uint32_t>(0x00);

                runtime_.write<uint32_t>(0x00, (iman & ~interrupter_pending) |
                                                   interrupter_enable);

                // IMAN.IE only enables this interrupter; USBCMD.INTE is the
                // global gate and stays clear until an IRQ route exists.
                const uint32_t command = common_.read<uint32_t>(operational(0));

                common_.write<uint32_t>(operational(0),
                                        command | operational_interrupt_enable);
            }

            void disable_interrupter() {
                if (!runtime_.mapped())
                    return;

                const uint32_t command = common_.read<uint32_t>(operational(0));

                if ((command & operational_interrupt_enable) != 0)
                    common_.write<uint32_t>(operational(0),
                                            command & ~operational_interrupt_enable);

                runtime_.write<uint32_t>(0x00, 0);
            }

            bool wait_command(uint64_t command_address, uint8_t* slot_result = nullptr) {
                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    trb event{};

                    if (!next_event(event)) {
                        astia::arch::cpu::relax();
                        continue;
                    }

                    if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) !=
                        trb_type::command_completion_event)
                        continue;

                    if (event.parameter.get() != command_address)
                        continue;

                    if (completion(event) != completion_code::success)
                        return false;

                    if (slot_result != nullptr)
                        *slot_result = completion_slot(event);

                    return true;
                }

                return false;
            }

            bool configure_interrupter() {
                auto* erst = static_cast<erst_entry*>(erst_memory_.data());

                runtime_.write<uint32_t>(0x00, 0);
                runtime_.write<uint32_t>(0x08, 1);
                runtime_.write<uint64_t>(0x10, erst_memory_.physical());
                runtime_.write<uint64_t>(0x18, event_physical_);

                return runtime_.read<uint64_t>(0x10) == erst_memory_.physical() &&
                       erst[0].address.get() == event_physical_;
            }

            bool configure_controller() {
                const uint64_t crcr = command_physical_ | 1u;

                common_.write<uint64_t>(operational(0x30), dcbaa_.physical());
                common_.write<uint64_t>(operational(0x18), crcr);
                log_value<xhci_logs>("crcr", crcr);
                common_.write<uint32_t>(operational(0x38), 1);

                if (!configure_interrupter())
                    return false;

                common_.write<uint32_t>(operational(0), operational_run_stop);

                return wait_status(status_halted, 0);
            }

            bool enable_slot(uint8_t& slot) override {
                uint64_t command_address = 0;

                if (!enqueue_command(0, 0, trb_type_bits(trb_type::enable_slot),
                                     command_address))
                    return false;

                uint8_t result = 0;

                if (!wait_command(command_address, &result) || result == 0 ||
                    result > capabilities_.max_slots)
                    return false;

                slot  = result;
                slot_ = result;

                log_value<xhci_logs>("enable slot trb", command_address);
                log_value<xhci_logs>("enable slot", result);

                return true;
            }

            bool disable_slot(uint8_t slot) {
                uint64_t command_address = 0;

                if (!enqueue_command(slot, 0, trb_type_bits(trb_type::disable_slot),
                                     command_address) ||
                    !wait_command(command_address))
                    return false;

                log_value<xhci_logs>("disable slot", slot);

                return true;
            }

            void make_input_context(uint8_t slot, uint8_t port, uint8_t slot_speed,
                                    uint16_t max_packet_size) {
                const unsigned context_size = capabilities_.context_size_64 ? 64 : 32;

                clear_bytes(input_memory_.data(), astia::mm::page_size);
                store32(input_memory_.data(), 4, (1u << 0) | (1u << endpoint_control));
                store32(input_memory_.data(), context_size + 0,
                        (static_cast<uint32_t>(slot_speed) << slot_speed_shift) |
                            (1u << context_entries_shift));
                store32(input_memory_.data(), context_size + 4,
                        static_cast<uint32_t>(port) << slot_port_shift);
                store32(input_memory_.data(), context_size + context_size + 4,
                        endpoint_error_count | endpoint_type_control |
                            (static_cast<uint32_t>(max_packet_size) << 16));
                store64(input_memory_.data(), context_size + context_size + 8,
                        transfer_memory_.physical() | 1u);
                store32(input_memory_.data(), context_size + context_size + 16, 8);
                store64(device_context_.data(), 0, 0);
                store64(static_cast<uint8_t*>(dcbaa_.data()) + slot * 8, 0,
                        device_context_.physical());
            }

            bool address_device(uint8_t slot, bool block_address, uint8_t port,
                                usb_speed speed, uint16_t max_packet_size) override {
                const uint8_t slot_speed = slot_context_speed(speed);
                if (slot_speed == 0)
                    return false;

                make_input_context(slot, port, slot_speed, max_packet_size);

                uint64_t       command_address = 0;
                const uint32_t control         = trb_type_bits(trb_type::address_device) |
                                         (block_address ? address_bsr : 0u);

                if (!enqueue_command(slot, input_memory_.physical(), control,
                                     command_address) ||
                    !wait_command(command_address))
                    return false;

                log_value<xhci_logs>("address device", slot);

                if (!block_address)
                    delay_ms(2); // USB 2.0 §9.2.6.3 after SET_ADDRESS

                return true;
            }

            void advance_keyboard_ring() {
                ++keyboard_enqueue_;

                if (keyboard_enqueue_ != transfer_ring_capacity - 1)
                    return;

                auto* ring = static_cast<trb*>(interrupt_memory_.data());

                ring[keyboard_enqueue_] =
                    make_link_trb(keyboard_ring_physical_, keyboard_cycle_);
                keyboard_cycle_   = !keyboard_cycle_;
                keyboard_enqueue_ = 0;
            }

            bool configure_keyboard_endpoint(uint8_t slot, uint8_t port, usb_speed speed,
                                             uint16_t              control_packet,
                                             const endpoint_model& endpoint) {
                if (slot == 0 || endpoint.number == 0 || endpoint.number > 15 ||
                    !endpoint.in || endpoint.type != transfer_type::interrupt ||
                    endpoint.max_packet_size < 8 || endpoint.interval == 0)
                    return false;

                const uint8_t endpoint_id =
                    static_cast<uint8_t>((endpoint.number << 1) | 1u);
                const uint8_t slot_speed = slot_context_speed(speed);

                if (slot_speed == 0)
                    return false;

                const unsigned context_size = capabilities_.context_size_64 ? 64 : 32;

                clear_bytes(input_memory_.data(), astia::mm::page_size);
                store32(input_memory_.data(), 4,
                        (1u << 0) | input_context_endpoint(endpoint_id));
                store32(
                    input_memory_.data(), context_size + 0,
                    (static_cast<uint32_t>(slot_speed) << slot_speed_shift) |
                        (static_cast<uint32_t>(endpoint_id) << context_entries_shift));
                store32(input_memory_.data(), context_size + 4,
                        static_cast<uint32_t>(port) << slot_port_shift);

                const unsigned control_offset = context_size + context_size;

                store32(input_memory_.data(), control_offset + 4,
                        endpoint_error_count | endpoint_type_control |
                            (static_cast<uint32_t>(control_packet) << 16));
                store64(input_memory_.data(), control_offset + 8,
                        transfer_memory_.physical() | 1u);
                store32(input_memory_.data(), control_offset + 16, 8);

                const unsigned endpoint_offset =
                    context_size + endpoint_id * context_size;

                store32(input_memory_.data(), endpoint_offset,
                        static_cast<uint32_t>(endpoint.interval) << 16);
                store32(input_memory_.data(), endpoint_offset + 4,
                        endpoint_error_count | endpoint_type_interrupt_in |
                            (static_cast<uint32_t>(endpoint.max_packet_size) << 16));
                store64(input_memory_.data(), endpoint_offset + 8,
                        keyboard_ring_physical_ | 1u);
                store32(input_memory_.data(), endpoint_offset + 16,
                        endpoint.max_packet_size);

                keyboard_enqueue_ = 0;
                keyboard_cycle_   = true;
                keyboard_         = {};
                interrupt_        = {};

                auto* ring = static_cast<trb*>(interrupt_memory_.data());

                for (unsigned index = 0; index < transfer_ring_capacity; ++index) {
                    ring[index] = {};
                }

                ring[transfer_ring_capacity - 1] =
                    make_link_trb(keyboard_ring_physical_, true);

                uint64_t       command_address = 0;
                const uint32_t control = trb_type_bits(trb_type::configure_endpoint);

                if (!enqueue_command(slot, input_memory_.physical(), control,
                                     command_address) ||
                    !wait_command(command_address))
                    return false;

                keyboard_endpoint_id_ = endpoint_id;
                keyboard_packet_size_ = endpoint.max_packet_size;

                return true;
            }

            bool configure_rndis_endpoints(uint8_t slot, uint8_t port, usb_speed speed,
                                           uint16_t              control_packet,
                                           const endpoint_model& bulk_in,
                                           const endpoint_model& bulk_out) {
                if (slot == 0 || bulk_in.number == 0 || bulk_out.number == 0 ||
                    bulk_in.number > 15 || bulk_out.number > 15 || !bulk_in.in ||
                    bulk_out.in || bulk_in.type != transfer_type::bulk ||
                    bulk_out.type != transfer_type::bulk ||
                    bulk_in.max_packet_size == 0 || bulk_out.max_packet_size == 0)
                    return false;

                const uint8_t bulk_in_id =
                    static_cast<uint8_t>((bulk_in.number << 1) | 1u);
                const uint8_t bulk_out_id = static_cast<uint8_t>(bulk_out.number << 1);
                const uint8_t slot_speed  = slot_context_speed(speed);

                if (slot_speed == 0 || bulk_in_id == bulk_out_id)
                    return false;

                const unsigned context_size   = capabilities_.context_size_64 ? 64 : 32;
                const unsigned control_offset = context_size + context_size;

                clear_bytes(input_memory_.data(), astia::mm::page_size);
                store32(input_memory_.data(), 4,
                        (1u << 0) | input_context_endpoint(bulk_in_id) |
                            input_context_endpoint(bulk_out_id));
                store32(input_memory_.data(), context_size + 0,
                        (static_cast<uint32_t>(slot_speed) << slot_speed_shift) |
                            (static_cast<uint32_t>(bulk_in_id > bulk_out_id ? bulk_in_id
                                                                            : bulk_out_id)
                             << context_entries_shift));
                store32(input_memory_.data(), context_size + 4,
                        static_cast<uint32_t>(port) << slot_port_shift);

                store32(input_memory_.data(), control_offset + 4,
                        endpoint_error_count | endpoint_type_control |
                            (static_cast<uint32_t>(control_packet) << 16));
                store64(input_memory_.data(), control_offset + 8,
                        transfer_memory_.physical() | 1u);
                store32(input_memory_.data(), control_offset + 16, 8);

                const unsigned in_offset  = context_size + bulk_in_id * context_size;
                const unsigned out_offset = context_size + bulk_out_id * context_size;

                store32(input_memory_.data(), in_offset,
                        static_cast<uint32_t>(bulk_in.interval) << 16);
                store32(input_memory_.data(), in_offset + 4,
                        endpoint_error_count | endpoint_type_bulk_in |
                            (static_cast<uint32_t>(bulk_in.max_packet_size) << 16));
                store64(input_memory_.data(), in_offset + 8,
                        rndis_bulk_in_ring_physical_ | 1u);
                store32(input_memory_.data(), in_offset + 16, bulk_in.max_packet_size);

                store32(input_memory_.data(), out_offset,
                        static_cast<uint32_t>(bulk_out.interval) << 16);
                store32(input_memory_.data(), out_offset + 4,
                        endpoint_error_count | endpoint_type_bulk_out |
                            (static_cast<uint32_t>(bulk_out.max_packet_size) << 16));
                store64(input_memory_.data(), out_offset + 8,
                        rndis_bulk_out_ring_physical_ | 1u);
                store32(input_memory_.data(), out_offset + 16, bulk_out.max_packet_size);

                rndis_bulk_in_id_      = bulk_in_id;
                rndis_bulk_out_id_     = bulk_out_id;
                rndis_bulk_in_packet_  = bulk_in.max_packet_size;
                rndis_bulk_out_packet_ = bulk_out.max_packet_size;
                rndis_bulk_in_         = {};
                rndis_bulk_out_        = {};

                auto* out_ring = static_cast<trb*>(network_memory_.data());
                auto* in_ring  = reinterpret_cast<trb*>(
                    static_cast<uint8_t*>(network_memory_.data()) + astia::mm::page_size);

                for (unsigned index = 0; index < rndis_ring_capacity; ++index) {
                    in_ring[index]  = {};
                    out_ring[index] = {};
                }

                in_ring[rndis_ring_capacity - 1] =
                    make_link_trb(rndis_bulk_in_ring_physical_, true);
                out_ring[rndis_ring_capacity - 1] =
                    make_link_trb(rndis_bulk_out_ring_physical_, true);

                rndis_in_enqueue_  = 0;
                rndis_out_enqueue_ = 0;
                rndis_in_cycle_    = true;
                rndis_out_cycle_   = true;

                uint64_t       command_address = 0;
                const uint32_t command = trb_type_bits(trb_type::configure_endpoint);

                return enqueue_command(slot, input_memory_.physical(), command,
                                       command_address) &&
                       wait_command(command_address);
            }

            bool submit_keyboard_transfer_locked() {
                if (keyboard_transfer_pending_ || !keyboard_active_ ||
                    keyboard_packet_size_ == 0 || interrupt_memory_.data() == nullptr)
                    return false;

                auto* buffer = static_cast<uint8_t*>(interrupt_memory_.data()) +
                               astia::mm::page_size;
                transfer_handle handle{};

                if (!interrupt_.submit(buffer, keyboard_buffer_physical_,
                                       keyboard_packet_size_, 0, handle))
                    return false;

                auto* ring = static_cast<trb*>(interrupt_memory_.data());

                ring[keyboard_enqueue_] = make_normal_trb(
                    keyboard_buffer_physical_, keyboard_packet_size_, 0, keyboard_cycle_);

                advance_keyboard_ring();

                keyboard_transfer_         = handle;
                keyboard_transfer_pending_ = true;

                memory_barrier();
                doorbells_.write<uint32_t>(slot_ * 4, keyboard_endpoint_id_);

                return true;
            }

            void service_keyboard_locked() {
                for (unsigned spin = 0; spin < event_capacity; ++spin) {
                    trb event{};

                    if (!next_event(event))
                        break;

                    if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) !=
                        trb_type::transfer_event)
                        continue;

                    if (completion_slot(event) != slot_)
                        continue;

                    const uint8_t endpoint =
                        static_cast<uint8_t>((event.control.get() >> 16) & 0x1fu);

                    if (endpoint != keyboard_endpoint_id_ || !keyboard_transfer_pending_)
                        continue;

                    if (!interrupt_.complete(keyboard_transfer_, completion(event),
                                             residual(event))) {
                        keyboard_transfer_pending_ = false;

                        continue;
                    }

                    const int64_t  result = interrupt_.result(keyboard_transfer_);
                    const uint32_t actual = interrupt_.actual(keyboard_transfer_);

                    (void) interrupt_.release(keyboard_transfer_);

                    keyboard_transfer_         = {};
                    keyboard_transfer_pending_ = false;

                    if (result >= 0) {
                        auto* buffer = static_cast<uint8_t*>(interrupt_memory_.data()) +
                                       astia::mm::page_size;

                        (void) keyboard_.receive(buffer, actual, keyboard_sink_);
                    }
                    else {
                        hid_logs::info("transfer failed");

                        keyboard_active_  = false;
                        keyboard_polling_ = false;
                    }
                }

                if (keyboard_active_ && !keyboard_transfer_pending_)
                    (void) submit_keyboard_transfer_locked();
            }

            static void keyboard_poll_entry(void* context) {
                auto* self = static_cast<controller*>(context);

                {
                    astia::arch::interrupt_spinlock_guard guard(self->keyboard_lock_);

                    self->keyboard_polling_ = false;

                    if (!self->started_ || self->quarantined_ || !self->keyboard_active_)
                        return;

                    self->service_keyboard_locked();
                }

                (void) self->start_keyboard_polling();
            }

            static void rndis_recycle_rx(void* context, int) {
                auto* self = static_cast<controller*>(context);

                self->rndis_rx_owned_ = false;

                (void) (self->ncm_mode_ ? self->submit_ncm_rx()
                                        : self->submit_rndis_rx());
            }

            bool rndis_control_out(const uint8_t* message, uint16_t length) {
                if (rndis_control_interface_ == nullptr || message == nullptr ||
                    length == 0)
                    return false;

                const setup_packet setup{0x21, rndis::request_send_encapsulated, 0,
                                         rndis_control_interface_->number, length};

                return control_transfer(slot_, setup, 64, const_cast<uint8_t*>(message),
                                        length) == length;
            }

            int ncm_control_transfer(uint8_t request_type, uint8_t request,
                                     uint16_t value, void* buffer, uint16_t length) {
                const setup_packet setup{request_type, request, value,
                                         ncm_control_interface_, length};

                return control_transfer(slot_, setup, 64, static_cast<uint8_t*>(buffer),
                                        length);
            }

            // NCM initialization is split in two: the parameter/format
            // requests are only valid while the data interface is in
            // alternate setting 0, and Linux cdc_ncm waits 10-20 ms after
            // them before selecting the data altsetting.  Android gadgets
            // reset the function if this order is not followed.
            bool begin_ncm_protocol() {
                uint8_t parameters[28]{};

                if (ncm_control_transfer(0xa1, ncm::request_get_ntb_parameters, 0,
                                         parameters, sizeof parameters) !=
                        static_cast<int>(sizeof parameters) ||
                    !ncm::parse_parameters(parameters, sizeof parameters, ncm_in_max_,
                                           ncm_out_max_, &ncm_out_divisor_,
                                           &ncm_out_remainder_, &ncm_out_alignment_,
                                           &ncm_out_datagrams_)) {
                    ncm_logs::info("parameters unavailable");

                    return false;
                }

                const uint16_t formats = ncm::ntb_formats(parameters);

                log_value<ncm_logs>("in max", ncm_in_max_);
                log_value<ncm_logs>("out max", ncm_out_max_);
                log_value<ncm_logs>("formats", formats);
                log_value<ncm_logs>("out divisor", ncm_out_divisor_);
                log_value<ncm_logs>("out remainder", ncm_out_remainder_);
                log_value<ncm_logs>("out alignment", ncm_out_alignment_);
                log_value<ncm_logs>("out datagrams", ncm_out_datagrams_);

                // Optional in NCM.  The Pixel stalls GET_NET_ADDRESS and
                // some gadgets do not implement CRC mode; use a locally
                // administered MAC and keep the device defaults.
                if (ncm_control_transfer(0x21, ncm::request_set_crc_mode, 0, nullptr, 0) <
                    0)
                    ncm_logs::info("crc mode unavailable");

                // The host shall only send SET_NTB_FORMAT while the data
                // interface is in alternate setting 0, and only when both
                // formats are supported.
                if ((formats & ncm::ntb32_supported) != 0) {
                    if (ncm_control_transfer(0x21, ncm::request_set_ntb_format, 0,
                                             nullptr, 0) < 0)
                        ncm_logs::info("ntb format unavailable");
                }

                return true;
            }

            bool finish_ncm_protocol() {
                ncm_in_max_ =
                    ncm_in_max_ > ncm_buffer_bytes ? ncm_buffer_bytes : ncm_in_max_;
                ncm_out_max_ =
                    ncm_out_max_ > ncm_buffer_bytes ? ncm_buffer_bytes : ncm_out_max_;

                if (ncm_in_max_ < 2048 || ncm_out_max_ < 2048)
                    return false;

                uint8_t input_size[4]{};

                ncm::make_ntb_input_size(input_size, ncm_in_max_);

                const int input =
                    ncm_control_transfer(0x21, ncm::request_set_ntb_input_size, 0,
                                         input_size, sizeof input_size);

                const int filter = ncm_control_transfer(
                    0x21, ncm::request_set_packet_filter,
                    ncm::packet_filter_directed | ncm::packet_filter_multicast |
                        ncm::packet_filter_all_multicast | ncm::packet_filter_broadcast,
                    nullptr, 0);

                if (input < 0 || filter < 0)
                    log_value<ncm_logs>("optional request stalled",
                                        (static_cast<uint64_t>(input < 0 ? 1 : 0) << 1) |
                                            (filter < 0 ? 1 : 0));

                rndis_device_.initialize("ncm", this);
                rndis_device_.set_kind(astia::net::link_kind::ethernet);
                rndis_device_.set_mac(ncm_host_mac_);
                rndis_device_.set_mtu(1500);
                rndis_device_.add_link_flags(astia::net::link_up);
                rndis_device_.set_generation(1);

                ncm_mode_    = true;
                rndis_ready_ = true;

                ncm_logs::info("ready");

                return true;
            }

            int rndis_control_in(uint8_t* response, uint16_t capacity) {
                if (rndis_control_interface_ == nullptr || response == nullptr ||
                    capacity == 0)
                    return -22;

                const setup_packet setup{0xa1, rndis::request_get_encapsulated, 0,
                                         rndis_control_interface_->number, capacity};

                return control_transfer(slot_, setup, 64, response, capacity);
            }

            bool rndis_command(const uint8_t* message, uint16_t length, uint32_t expected,
                               uint8_t* response, uint16_t response_capacity,
                               uint32_t& response_length) {
                if (!rndis_control_out(message, length))
                    return false;

                int received = -1;

                for (unsigned attempt = 0; attempt < 8 && received <= 0; ++attempt) {
                    received = rndis_control_in(response, response_capacity);
                }

                if (received <= 0)
                    return false;

                response_length = static_cast<uint32_t>(received);

                return received >= 4 && rndis::le32(response) == expected;
            }

            uint32_t next_rndis_request_id() {
                const uint32_t result = rndis_request_id_++;

                if (rndis_request_id_ == 0)
                    rndis_request_id_ = 1;

                return result;
            }

            bool initialize_rndis_protocol() {
                uint8_t        command[64]{};
                uint8_t        response[256]{};
                uint32_t       response_length = 0;
                const uint32_t initialize_id   = next_rndis_request_id();

                rndis::make_initialize(command, initialize_id);

                if (!rndis_command(command, 24, rndis::message_initialize_done, response,
                                   sizeof response, response_length) ||
                    !rndis::initialize_complete(response, response_length, initialize_id))
                    return false;

                uint8_t  address[6]{};
                uint32_t address_length = 0;

                for (unsigned attempt = 0; attempt < 2; ++attempt) {
                    const uint32_t oid      = attempt == 0
                                                  ? rndis::oid_802_3_current_address
                                                  : rndis::oid_802_3_permanent_address;
                    const uint32_t query_id = next_rndis_request_id();

                    rndis::make_query(command, query_id, oid);

                    response_length = 0;

                    if (!rndis_command(command, 28, rndis::message_query_done, response,
                                       sizeof response, response_length) ||
                        !rndis::query_complete(response, response_length, query_id,
                                               address, sizeof address, address_length) ||
                        address_length != sizeof address)
                        continue;

                    break;
                }

                if (address_length != sizeof address)
                    return false;

                const uint32_t filter_id = next_rndis_request_id();

                rndis::make_set_filter(command, filter_id,
                                       rndis::packet_filter_directed |
                                           rndis::packet_filter_multicast |
                                           rndis::packet_filter_all_multicast |
                                           rndis::packet_filter_broadcast);

                response_length = 0;

                if (!rndis_command(command, 32, rndis::message_set_done, response,
                                   sizeof response, response_length) ||
                    !rndis::set_complete(response, response_length, filter_id))
                    return false;

                rndis_device_.initialize("rndis", this);
                rndis_device_.set_kind(astia::net::link_kind::ethernet);
                rndis_device_.set_mac(address);
                rndis_device_.set_mtu(1500);
                rndis_device_.add_link_flags(astia::net::link_up);
                rndis_device_.set_generation(1);

                rndis_ready_ = true;

                rndis_logs::info("ready");

                return true;
            }

            static void enqueue_bulk_trb(trb* ring, unsigned& enqueue, bool& cycle,
                                         uint64_t physical, const trb& descriptor) {
                trb value = descriptor;

                value.control = (value.control & ~trb_cycle) | (cycle ? trb_cycle : 0u);

                ring[enqueue] = value;

                ++enqueue;

                if (enqueue == rndis_ring_capacity - 1) {
                    ring[enqueue] = make_link_trb(physical, cycle);
                    cycle         = !cycle;
                    enqueue       = 0;
                }
            }

            bool submit_rndis_rx() {
                if (!rndis_ready_ || rndis_bulk_in_pending_ || rndis_rx_owned_ ||
                    rndis_rx_buffer_ == nullptr)
                    return false;

                transfer_handle handle{};

                const uint32_t receive_capacity =
                    ncm_mode_ && ncm_in_max_ != 0 ? ncm_in_max_ : astia::mm::page_size;

                if (!rndis_bulk_in_.submit(rndis_rx_buffer_, rndis_rx_buffer_physical_,
                                           receive_capacity, 0, handle))
                    return false;

                const trb* descriptor = rndis_bulk_in_.descriptor(handle);
                auto*      ring       = reinterpret_cast<trb*>(
                    static_cast<uint8_t*>(network_memory_.data()) + astia::mm::page_size);

                if (descriptor == nullptr)
                    return false;

                enqueue_bulk_trb(ring, rndis_in_enqueue_, rndis_in_cycle_,
                                 rndis_bulk_in_ring_physical_, *descriptor);

                rndis_bulk_in_transfer_ = handle;
                rndis_bulk_in_pending_  = true;

                memory_barrier();
                doorbells_.write<uint32_t>(slot_ * 4, rndis_bulk_in_id_);

                return true;
            }

            bool submit_rndis_tx(const astia::net::tx_request& request) {
                if (rndis_bulk_out_pending_ || rndis_tx_buffer_ == nullptr ||
                    request.data == nullptr || request.length == 0)
                    return false;

                uint32_t message_length = 0;

                if (!rndis::make_packet(rndis_tx_buffer_, astia::mm::page_size,
                                        request.data, request.length, message_length))
                    return false;

                transfer_handle handle{};

                if (!rndis_bulk_out_.submit(rndis_tx_buffer_, rndis_tx_buffer_physical_,
                                            message_length, 0, handle))
                    return false;

                const trb* descriptor = rndis_bulk_out_.descriptor(handle);
                auto*      ring       = static_cast<trb*>(network_memory_.data());

                if (descriptor == nullptr)
                    return false;

                enqueue_bulk_trb(ring, rndis_out_enqueue_, rndis_out_cycle_,
                                 rndis_bulk_out_ring_physical_, *descriptor);

                rndis_active_tx_         = request;
                rndis_bulk_out_transfer_ = handle;
                rndis_bulk_out_pending_  = true;

                memory_barrier();
                doorbells_.write<uint32_t>(slot_ * 4, rndis_bulk_out_id_);

                return true;
            }

            bool submit_ecm_tx(const astia::net::tx_request& request) {
                if (rndis_bulk_out_pending_ || rndis_tx_buffer_ == nullptr ||
                    request.data == nullptr || request.length == 0 ||
                    request.length > astia::mm::page_size)
                    return false;

                for (uint32_t index = 0; index < request.length; ++index) {
                    rndis_tx_buffer_[index] = request.data[index];
                }

                transfer_handle handle{};

                if (!rndis_bulk_out_.submit(rndis_tx_buffer_, rndis_tx_buffer_physical_,
                                            request.length, 0, handle))
                    return false;

                const trb* descriptor = rndis_bulk_out_.descriptor(handle);
                auto*      ring       = static_cast<trb*>(network_memory_.data());

                if (descriptor == nullptr)
                    return false;

                enqueue_bulk_trb(ring, rndis_out_enqueue_, rndis_out_cycle_,
                                 rndis_bulk_out_ring_physical_, *descriptor);

                rndis_active_tx_         = request;
                rndis_bulk_out_transfer_ = handle;
                rndis_bulk_out_pending_  = true;

                memory_barrier();
                doorbells_.write<uint32_t>(slot_ * 4, rndis_bulk_out_id_);

                return true;
            }

            bool submit_ncm_rx() {
                return submit_rndis_rx();
            }

            bool submit_ncm_tx(const astia::net::tx_request& request) {
                if (rndis_bulk_out_pending_ || rndis_tx_buffer_ == nullptr ||
                    request.data == nullptr || request.length == 0)
                    return false;

                uint32_t block_length = 0;

                if (!ncm::make_ntb16(rndis_tx_buffer_, ncm_out_max_, request.data,
                                     request.length, block_length, ncm_tx_sequence_++,
                                     ncm_out_divisor_, ncm_out_remainder_,
                                     ncm_out_alignment_, ncm_out_datagrams_))
                    return false;

                transfer_handle handle{};

                if (!rndis_bulk_out_.submit(rndis_tx_buffer_, rndis_tx_buffer_physical_,
                                            block_length, 0, handle))
                    return false;

                const trb* descriptor = rndis_bulk_out_.descriptor(handle);
                auto*      ring       = static_cast<trb*>(network_memory_.data());

                if (descriptor == nullptr)
                    return false;

                enqueue_bulk_trb(ring, rndis_out_enqueue_, rndis_out_cycle_,
                                 rndis_bulk_out_ring_physical_, *descriptor);

                rndis_active_tx_         = request;
                rndis_bulk_out_transfer_ = handle;
                rndis_bulk_out_pending_  = true;

                memory_barrier();
                doorbells_.write<uint32_t>(slot_ * 4, rndis_bulk_out_id_);

                return true;
            }

            void service_rndis_locked() {
                for (unsigned spin = 0; spin < event_capacity; ++spin) {
                    trb event{};

                    if (!next_event(event))
                        break;

                    if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) !=
                        trb_type::transfer_event)
                        continue;

                    if (completion_slot(event) != slot_)
                        continue;

                    const uint8_t endpoint =
                        static_cast<uint8_t>((event.control.get() >> 16) & 0x1fu);

                    if (endpoint == rndis_bulk_in_id_ && rndis_bulk_in_pending_) {
                        if (!rndis_bulk_in_.complete(rndis_bulk_in_transfer_,
                                                     completion(event),
                                                     residual(event))) {
                            rndis_bulk_in_pending_ = false;

                            continue;
                        }

                        const int64_t result =
                            rndis_bulk_in_.result(rndis_bulk_in_transfer_);
                        const uint32_t actual =
                            rndis_bulk_in_.actual(rndis_bulk_in_transfer_);

                        (void) rndis_bulk_in_.release(rndis_bulk_in_transfer_);

                        rndis_bulk_in_transfer_ = {};
                        rndis_bulk_in_pending_  = false;

                        if (result >= 0) {
                            uint32_t data_offset = 0;
                            uint32_t data_length = 0;

                            bool packet_valid = false;

                            if (ncm_mode_) {
                                packet_valid = ncm::packet_view(rndis_rx_buffer_, actual,
                                                                data_offset, data_length);
                            }
                            else if (ecm_mode_) {
                                data_offset  = 0;
                                data_length  = actual;
                                packet_valid = actual >= 14;
                            }
                            else {
                                packet_valid = rndis::packet_view(
                                    rndis_rx_buffer_, actual, data_offset, data_length);
                            }

                            if (packet_valid && data_length <= 2048) {
                                const unsigned next = (rx_head_ + 1) % rx_queue_capacity;
                                if (next != rx_tail_) {
                                    rx_slots_[rx_head_].length =
                                        static_cast<uint16_t>(data_length);

                                    for (uint32_t index = 0; index < data_length;
                                         ++index) {
                                        rx_slots_[rx_head_].data[index] =
                                            rndis_rx_buffer_[data_offset + index];
                                    }

                                    rx_head_ = next;
                                }
                            }
                        }

                        rndis_rx_owned_ = false;

                        (void) submit_rndis_rx();
                    }
                    else if (endpoint == rndis_bulk_out_id_ && rndis_bulk_out_pending_) {
                        (void) rndis_bulk_out_.complete(
                            rndis_bulk_out_transfer_, completion(event), residual(event));
                        (void) rndis_bulk_out_.release(rndis_bulk_out_transfer_);

                        rndis_bulk_out_transfer_ = {};
                        rndis_bulk_out_pending_  = false;

                        if (rndis_active_tx_.reclaim != nullptr)
                            (void) rndis_device_.tx().complete(rndis_active_tx_, 0);

                        rndis_active_tx_ = {};

                        (void) rndis_device_.tx().poll();
                    }
                }

                if (!rndis_bulk_out_pending_) {
                    astia::net::tx_request request{};

                    if (rndis_device_.tx().dequeue(request)) {
                        const bool submitted = ncm_mode_   ? submit_ncm_tx(request)
                                               : ecm_mode_ ? submit_ecm_tx(request)
                                                           : submit_rndis_tx(request);
                        if (!submitted)
                            (void) rndis_device_.tx().complete(request, -22);
                    }
                }
            }

            static void rndis_poll_entry(void* context) {
                auto* self = static_cast<controller*>(context);

                bool service = false;

                {
                    astia::arch::interrupt_spinlock_guard guard(self->rndis_lock_);

                    self->rndis_polling_ = false;

                    if (!self->started_ || self->quarantined_ || !self->rndis_ready_)
                        return;

                    service = self->service_started_;
                    if (!service)
                        self->service_rndis_locked();
                }

                if (service)
                    self->service_kick();
                else
                    self->service_rx_queue();

                // The 100 ms timer is the safety net for controllers whose
                // transfer interrupts never arrive; it must keep rearming even
                // when the bottom half exists.
                (void) self->start_rndis_polling();
            }

            bool start_rndis_polling() {
                const astia::u32 hz = astia::arch::timer_hz();

                if (hz == 0 || !rndis_ready_)
                    return false;

                const astia::u64 milliseconds =
                    irq_active_.load(astia::memory_order::acquire) ? 100u : 1u;

                astia::u64 ticks =
                    (static_cast<astia::u64>(hz) * milliseconds + 999u) / 1000u;
                if (ticks == 0)
                    ticks = 1;

                {
                    astia::arch::interrupt_spinlock_guard guard(rndis_lock_);

                    if (rndis_polling_)
                        return true;

                    rndis_polling_ = true;
                }

                if (!astia::core::detail::arm_timer_callback(this, rndis_poll_entry,
                                                             ticks)) {
                    astia::arch::interrupt_spinlock_guard guard(rndis_lock_);

                    rndis_polling_ = false;

                    return false;
                }

                return true;
            }

            static void rndis_kick_tx(void* context) {
                auto* self = static_cast<controller*>(context);

                self->service_kick();
            }

            static void rndis_quiesce_tx(void* context) {
                auto* self = static_cast<controller*>(context);

                astia::arch::interrupt_spinlock_guard guard(self->rndis_lock_);

                self->rndis_bulk_out_pending_  = false;
                self->rndis_bulk_out_transfer_ = {};
                self->rndis_active_tx_         = {};

                // Do not reset the tx path from its own quiesce callback:
                // reset() invokes this hook, so doing so would recurse and
                // re-enter rndis_lock_ forever.
            }

            bool start_rndis(uint8_t port, const device_model& device) {
                if (device.configuration_count == 0)
                    return false;

                rndis::interface_pair pair{};

                if (!rndis::find_interface_pair(device.configurations[0], pair) ||
                    !rndis::valid_pair(pair))
                    return false;

                const endpoint_model* bulk_in  = rndis::bulk_in_endpoint(*pair.data);
                const endpoint_model* bulk_out = rndis::bulk_out_endpoint(*pair.data);

                if (pair.data->alternate != 0) {
                    const setup_packet set_interface{0x01, 0x0b, pair.data->alternate,
                                                     pair.data->number, 0};

                    if (control_transfer(slot_, set_interface,
                                         device.descriptor.max_packet_size0, nullptr,
                                         0) < 0)
                        return false;
                }

                if (!configure_rndis_endpoints(slot_, port, device.speed,
                                               device.descriptor.max_packet_size0,
                                               *bulk_in, *bulk_out))
                    return false;

                rndis_control_interface_ = pair.control;
                rndis_data_interface_    = pair.data;

                if (!initialize_rndis_protocol())
                    return false;

                rndis_device_.tx().set_quiesce(&controller::rndis_quiesce_tx, this);
                rndis_device_.tx().set_kick(&controller::rndis_kick_tx, this);

                return true;
            }

            bool read_ncm_host_mac(const device_model& device) {
                const uint8_t* configuration = enumerator_.configuration_bytes();
                const uint32_t total         = device.configurations[0].total_length;

                if (configuration == nullptr || total < 11)
                    return false;

                uint8_t string_index = 0;

                for (uint32_t offset = 0; offset + 3 <= total;) {
                    const uint8_t length = configuration[offset];
                    if (length < 2)
                        break;

                    // CDC Ethernet Networking functional descriptor.
                    if (length >= 4 && configuration[offset + 1] == 0x24 &&
                        configuration[offset + 2] == 0x0f) {
                        string_index = configuration[offset + 3];

                        break;
                    }

                    offset += length;
                }

                if (string_index == 0)
                    return false;

                uint8_t            string[256]{};
                const setup_packet request{0x80, 6,
                                           static_cast<uint16_t>(0x0300u | string_index),
                                           0x0409, static_cast<uint16_t>(sizeof string)};

                const int received =
                    control_transfer(slot_, request, device.descriptor.max_packet_size0,
                                     string, static_cast<uint16_t>(sizeof string));

                if (received < 4 || string[1] != 3)
                    return false;

                uint8_t digits[12]{};

                unsigned count = 0;

                for (int index = 2; index + 1 < received && count < 12; index += 2) {
                    const uint8_t character = string[index];

                    if (character >= '0' && character <= '9')
                        digits[count++] = static_cast<uint8_t>(character - '0');
                    else if (character >= 'A' && character <= 'F')
                        digits[count++] = static_cast<uint8_t>(character - 'A' + 10);
                    else if (character >= 'a' && character <= 'f')
                        digits[count++] = static_cast<uint8_t>(character - 'a' + 10);
                }

                if (count != 12)
                    return false;

                for (unsigned index = 0; index < 6; ++index) {
                    ncm_host_mac_[index] = static_cast<uint8_t>((digits[index * 2] << 4) |
                                                                digits[index * 2 + 1]);
                }

                return true;
            }

            bool start_ncm(uint8_t port, const device_model& device) {
                if (device.configuration_count == 0)
                    return false;

                ncm::interface_pair pair{};

                if (!ncm::find_interface_pair(device.configurations[0], pair))
                    return false;

                const endpoint_model* bulk_in  = ncm::bulk_in_endpoint(*pair.data);
                const endpoint_model* bulk_out = ncm::bulk_out_endpoint(*pair.data);

                ncm_control_interface_ = pair.control->number;
                ncm_data_interface_    = pair.data->number;

                if (read_ncm_host_mac(device))
                    ncm_logs::info("host mac from descriptor");
                else
                    ncm_logs::info("host mac unavailable");

                log_value<ncm_logs>("host mac",
                                    (static_cast<uint64_t>(ncm_host_mac_[0]) << 40) |
                                        (static_cast<uint64_t>(ncm_host_mac_[1]) << 32) |
                                        (static_cast<uint64_t>(ncm_host_mac_[2]) << 24) |
                                        (static_cast<uint64_t>(ncm_host_mac_[3]) << 16) |
                                        (static_cast<uint64_t>(ncm_host_mac_[4]) << 8) |
                                        ncm_host_mac_[5]);

                log_value<ncm_logs>(
                    "interfaces",
                    static_cast<uint64_t>(ncm_control_interface_) |
                        (static_cast<uint64_t>(ncm_data_interface_) << 8) |
                        (static_cast<uint64_t>(pair.data->alternate) << 16));
                log_value<ncm_logs>(
                    "bulk in",
                    static_cast<uint64_t>(bulk_in->number) |
                        (static_cast<uint64_t>(bulk_in->max_packet_size) << 8) |
                        (static_cast<uint64_t>(bulk_in->interval) << 24));
                log_value<ncm_logs>(
                    "bulk out",
                    static_cast<uint64_t>(bulk_out->number) |
                        (static_cast<uint64_t>(bulk_out->max_packet_size) << 8) |
                        (static_cast<uint64_t>(bulk_out->interval) << 24));

                const auto set_data_alt = [&](uint8_t alternate) {
                    const setup_packet set_interface{0x01, 0x0b, alternate,
                                                     ncm_data_interface_, 0};

                    return control_transfer(slot_, set_interface,
                                            device.descriptor.max_packet_size0, nullptr,
                                            0) >= 0;
                };

                // Apply the cdc_ncm reset/init sequence: toggle the data
                // interface to force a reset, initialize in alternate
                // setting 0, let the gadget settle, then select the data
                // altsetting and enable the endpoints.
                if (pair.data->alternate != 0 &&
                    (!set_data_alt(pair.data->alternate) || !set_data_alt(0)))
                    return false;

                if (!begin_ncm_protocol())
                    return false;

                delay_ms(20);

                if (pair.data->alternate != 0 && !set_data_alt(pair.data->alternate))
                    return false;

                if (!configure_rndis_endpoints(slot_, port, device.speed,
                                               device.descriptor.max_packet_size0,
                                               *bulk_in, *bulk_out))
                    return false;

                if (!finish_ncm_protocol())
                    return false;

                rndis_device_.tx().set_quiesce(&controller::rndis_quiesce_tx, this);
                rndis_device_.tx().set_kick(&controller::rndis_kick_tx, this);

                return true;
            }

            bool start_ecm(uint8_t port, const device_model& device) {
                if (device.configuration_count == 0)
                    return false;

                ecm::interface_pair pair{};

                if (!ecm::find_interface_pair(device.configurations[0], pair))
                    return false;

                const endpoint_model* bulk_in  = ecm::bulk_in_endpoint(*pair.data);
                const endpoint_model* bulk_out = ecm::bulk_out_endpoint(*pair.data);

                if (pair.data->alternate != 0) {
                    const setup_packet set_interface{0x01, 0x0b, pair.data->alternate,
                                                     pair.data->number, 0};

                    if (control_transfer(slot_, set_interface,
                                         device.descriptor.max_packet_size0, nullptr,
                                         0) < 0)
                        return false;
                }

                if (!configure_rndis_endpoints(slot_, port, device.speed,
                                               device.descriptor.max_packet_size0,
                                               *bulk_in, *bulk_out))
                    return false;

                rndis_control_interface_ = pair.control;
                rndis_data_interface_    = pair.data;

                const uint8_t fallback[6] = {0x02, 0, 0, 0, 0, 1};

                for (unsigned index = 0; index < sizeof ncm_host_mac_; ++index) {
                    ncm_host_mac_[index] = fallback[index];
                }

                (void) read_ncm_host_mac(device);

                const setup_packet packet_filter{0x21, 0x43, 0x0c, pair.control->number,
                                                 0};

                (void) control_transfer(slot_, packet_filter,
                                        device.descriptor.max_packet_size0, nullptr, 0);

                rndis_device_.initialize("ecm", this);
                rndis_device_.set_kind(astia::net::link_kind::ethernet);
                rndis_device_.set_mac(ncm_host_mac_);
                rndis_device_.set_mtu(1500);
                rndis_device_.add_link_flags(astia::net::link_up);
                rndis_device_.set_generation(1);

                ncm_mode_    = false;
                ecm_mode_    = true;
                rndis_ready_ = true;

                ecm_logs::info("ready");

                rndis_device_.tx().set_quiesce(&controller::rndis_quiesce_tx, this);
                rndis_device_.tx().set_kick(&controller::rndis_kick_tx, this);

                return true;
            }

            bool register_rndis() {
                const auto generated = astia::core::name::get_network<
                    astia::core::name::network::ethernet>();
                if (!generated)
                    return false;

                rndis_device_.set_name(generated.c_str());

                if (!astia::di::current()
                         .resolve<astia::net::registry>()
                         ->register_device(rndis_device_))
                    return false;

                rndis_registered_ = true;

                return true;
            }

            bool activate_rndis() {
                if (!rndis_ready_ || !rndis_registered_)
                    return false;

                if (!submit_rndis_rx())
                    return false;

                return start_rndis_polling();
            }

            void deactivate_rndis() {
                (void) astia::core::detail::quiesce_timer(this);

                {
                    astia::arch::interrupt_spinlock_guard guard(rndis_lock_);

                    rndis_ready_             = false;
                    rndis_polling_           = false;
                    rndis_rx_owned_          = false;
                    rndis_bulk_in_pending_   = false;
                    rndis_bulk_out_pending_  = false;
                    rndis_bulk_in_transfer_  = {};
                    rndis_bulk_out_transfer_ = {};
                    rndis_active_tx_         = {};
                    rndis_bulk_in_           = {};
                    rndis_bulk_out_          = {};
                    rx_head_                 = 0;
                    rx_tail_                 = 0;
                }

                // reset() calls rndis_quiesce_tx(), which takes rndis_lock_:
                // it must run after the guard above has been released.
                rndis_device_.tx().reset();
            }

            bool start_keyboard_polling() {
                const astia::u32 hz = astia::arch::timer_hz();
                if (hz == 0)
                    return false;

                const astia::u64 milliseconds =
                    irq_active_.load(astia::memory_order::acquire) ? 100u : 1u;

                astia::u64 ticks =
                    (static_cast<astia::u64>(hz) * milliseconds + 999u) / 1000u;
                if (ticks == 0)
                    ticks = 1;

                {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    if (!keyboard_active_ || keyboard_polling_)
                        return keyboard_active_;

                    keyboard_polling_ = true;
                }

                if (!astia::core::detail::arm_timer_callback(this, keyboard_poll_entry,
                                                             ticks)) {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    keyboard_polling_ = false;
                    keyboard_active_  = false;

                    hid_logs::info("poll unavailable");

                    return false;
                }

                return true;
            }

            void detach_usb_node() {
                if (usb_node_) {
                    usb_node_->detach();

                    usb_node_ = {};
                }
            }

            static char* append_identity(char* cursor, astia::u32 identity) {
                char     digits[10];
                unsigned count = 0;

                do {
                    digits[count++] = static_cast<char>('0' + identity % 10);
                    identity /= 10;
                } while (identity != 0);

                while (count != 0) {
                    *cursor++ = digits[--count];
                }

                return cursor;
            }

            static bool has_boot_keyboard(const device_model& device) {
                if (device.configuration_count == 0)
                    return false;

                const configuration_model& configuration = device.configurations[0];

                for (unsigned index = 0; index < configuration.interface_count; ++index) {
                    const interface_model& current = configuration.interfaces[index];

                    if (!hid::is_boot_keyboard(current))
                        continue;

                    const endpoint_model* endpoint = hid::interrupt_in_endpoint(current);

                    if (endpoint != nullptr && endpoint->max_packet_size >= 8 &&
                        endpoint->interval != 0)
                        return true;
                }

                return false;
            }

            /// Pick the network protocol the enumerated configuration speaks.
            /// This is the same preference order the old attach loop used, but
            /// it only selects which driver may bind, not the setup itself.
            static bool detect_network_protocol(const device_model& device,
                                                function_protocol&  protocol) {
                if (device.configuration_count == 0)
                    return false;

                const configuration_model& configuration = device.configurations[0];

                rndis::interface_pair rndis_pair{};

                if (rndis::find_interface_pair(configuration, rndis_pair) &&
                    rndis::valid_pair(rndis_pair)) {
                    protocol = function_protocol::rndis;

                    return true;
                }

                ncm::interface_pair ncm_pair{};

                if (ncm::find_interface_pair(configuration, ncm_pair)) {
                    protocol = function_protocol::ncm;

                    return true;
                }

                ecm::interface_pair ecm_pair{};

                if (ecm::find_interface_pair(configuration, ecm_pair)) {
                    protocol = function_protocol::ecm;

                    return true;
                }

                return false;
            }

            /// Publish the enumerated device and its function on the USB bus.
            /// Drivers bind to the function node, not to the controller's
            /// private state, so the controller no longer chooses NCM or ECM.
            bool publish_function(uint8_t port, astia::hw::usb_function_kind kind,
                                  function_protocol protocol) {
                static astia::u32 next_usb_identity = 0;
                const astia::u32  identity          = next_usb_identity++;

                char name[astia::hw::node::max_name] = "usb:";

                char* cursor = append_identity(name + 4, identity);

                *cursor = '\0';

                detach_function();

                usb_node_ = astia::hw::make_usb_device(name, identity);

                if (!usb_node_ || !usb_bus().add_child(usb_node_)) {
                    usb_node_ = {};

                    return false;
                }

                usb_logs::info("device attached");

                char     function_name[astia::hw::node::max_name];
                unsigned length = 0;

                while (name[length] != '\0' && length + 3 < sizeof function_name) {
                    function_name[length] = name[length];

                    ++length;
                }

                function_name[length++] = ':';
                function_name[length++] = 'f';
                function_name[length]   = '\0';

                function_node_ =
                    astia::hw::make_usb_function(function_name, identity, kind);

                if (!function_node_) {
                    detach_usb_node();

                    return false;
                }

                // The class drivers cast this opaque pointer straight to
                // function_host*: store that subobject, not the most-derived
                // controller (a secondary base sits at a nonzero offset).
                function_node_->context(static_cast<function_host*>(this));
                // The argument is opaque to the core: low byte is the port,
                // next byte is the function protocol the driver matches on.
                function_node_->argument(static_cast<astia::u64>(port) |
                                         (static_cast<astia::u64>(protocol) << 8));

                if (active_device_.configuration_count != 0 &&
                    active_device_.configurations[0].interface_count != 0) {
                    const interface_model& first =
                        active_device_.configurations[0].interfaces[0];

                    function_node_->interface_class    = first.interface_class;
                    function_node_->interface_subclass = first.interface_subclass;
                    function_node_->interface_protocol = first.interface_protocol;
                }

                if (!usb_node_->add_child(function_node_)) {
                    function_node_ = {};

                    detach_usb_node();

                    return false;
                }

                return true;
            }

            bool bind_function() {
                active_function_ = {};

                if (!function_node_)
                    return false;

                astia::mm::shptr<astia::hw::device_info> candidate(function_node_);

                const astia::i64 bound =
                    astia::di::current()
                        .resolve<astia::hw::driver_registry>()
                        ->bind_device_sync(
                            static_cast<astia::mm::shptr<astia::hw::device_info>&&>(
                                candidate),
                            active_function_);

                if (bound != 0)
                    xhci_logs::info("class bind failed: %d", static_cast<int>(bound));

                return bound == 0;
            }

            void detach_function() {
                if (active_function_.valid()) {
                    (void) astia::di::current()
                        .resolve<astia::hw::driver_registry>()
                        ->unbind_sync(active_function_);

                    active_function_ = {};
                }

                if (function_node_) {
                    function_node_->detach();

                    function_node_ = {};
                }

                detach_usb_node();
            }

            public:
            astia::i64 start_function(int protocol, uint8_t port) {
                if (protocol == static_cast<int>(function_protocol::hid))
                    return start_keyboard(port, active_device_) == 0 ? 0 : -ENODEV;

                bool started = false;

                switch (static_cast<function_protocol>(protocol)) {
                case function_protocol::rndis:
                    started = start_rndis(port, active_device_);
                    break;
                case function_protocol::ncm:
                    started = start_ncm(port, active_device_);
                    break;
                case function_protocol::ecm:
                    started = start_ecm(port, active_device_);
                    break;
                default:
                    break;
                }

                if (!started)
                    return -ENODEV;

                if (!register_rndis_device()) {
                    detach_network();

                    return -EIO;
                }

                drive(astia::net::bus::bind(rndis_device_));

                if (!activate_rndis_device()) {
                    detach_network();

                    return -EIO;
                }

                return 0;
            }

            void stop_function(int protocol) {
                if (protocol == static_cast<int>(function_protocol::hid))
                    deactivate_keyboard();
                else
                    detach_network();
            }

            // function_host: the controller-neutral interface the shared
            // class drivers use.
            int host_start_function(int protocol, uint8_t port) override {
                return static_cast<int>(start_function(protocol, port));
            }

            void host_stop_function(int protocol) override {
                stop_function(protocol);
            }

            private:
            void deactivate_keyboard() {
                {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    keyboard_active_           = false;
                    keyboard_polling_          = false;
                    keyboard_transfer_pending_ = false;
                    keyboard_transfer_         = {};
                    keyboard_                  = {};
                    interrupt_                 = {};

                    if (keyboard_input_.valid()) {
                        astia::input::close_device(keyboard_input_);

                        keyboard_input_ = {};
                    }
                }

                (void) astia::core::detail::quiesce_timer(this);
            }

            public:
            int start_keyboard(uint8_t port, const device_model& device) {
                if (device.configuration_count == 0)
                    return -95;

                const configuration_model& configuration = device.configurations[0];

                const interface_model* selected = nullptr;
                const endpoint_model*  endpoint = nullptr;

                for (unsigned index = 0; index < configuration.interface_count; ++index) {
                    const interface_model& current = configuration.interfaces[index];

                    if (!hid::is_boot_keyboard(current))
                        continue;

                    const endpoint_model* candidate = hid::interrupt_in_endpoint(current);

                    if (candidate == nullptr || candidate->max_packet_size < 8 ||
                        candidate->interval == 0)
                        continue;

                    selected = &current;
                    endpoint = candidate;

                    break;
                }

                if (selected == nullptr || endpoint == nullptr) {
                    hid_logs::info("interface unavailable");

                    return -95;
                }

                if (!configure_keyboard_endpoint(slot_, port, device.speed,
                                                 device.descriptor.max_packet_size0,
                                                 *endpoint)) {
                    hid_logs::info("endpoint unavailable");

                    return -95;
                }

                const setup_packet protocol{0x21, 0x0b, 0, selected->number, 0};

                if (control_transfer(slot_, protocol, device.descriptor.max_packet_size0,
                                     nullptr, 0) < 0) {
                    hid_logs::info("boot protocol failed");

                    return -95;
                }

                {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    if (!keyboard_input_.valid())
                        keyboard_input_ = astia::input::open_device();
                    else
                        astia::input::reset_device(keyboard_input_);

                    if (!keyboard_input_.valid()) {
                        hid_logs::info("input unavailable");

                        return -19;
                    }

                    keyboard_active_ = true;

                    if (!submit_keyboard_transfer_locked()) {
                        keyboard_active_ = false;

                        astia::input::close_device(keyboard_input_);

                        keyboard_input_ = {};

                        hid_logs::info("report submit failed");

                        return -110;
                    }
                }

                if (!start_keyboard_polling()) {
                    deactivate_keyboard();

                    return -110;
                }

                hid_logs::info("ready");

                return 0;
            }

            bool register_rndis_device() {
                return register_rndis();
            }

            bool activate_rndis_device() {
                return activate_rndis();
            }

            private:
            bool reset_port(uint8_t port, usb_speed& speed) override {
                if (port == 0 || port > capabilities_.max_ports) {
                    log_value<xhci_logs>("port invalid", port);

                    return false;
                }

                const unsigned offset = operational(0x400 + (port - 1) * 0x10);

                uint32_t status = common_.read<uint32_t>(offset);
                log_value<xhci_logs>("port status", status);

                if ((status & port_connected) == 0) {
                    log_value<xhci_logs>("port disconnected", port);

                    return false;
                }

                common_.write<uint32_t>(offset, status | port_reset);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    status = common_.read<uint32_t>(offset);

                    if ((status & port_reset) == 0)
                        break;

                    astia::arch::cpu::relax();
                }

                if ((status & port_reset) != 0 || (status & port_enabled) == 0) {
                    log_value<xhci_logs>("port reset failed", status);

                    return false;
                }

                const uint8_t value =
                    static_cast<uint8_t>((status >> port_speed_shift) & 0xfu);

                switch (value) {
                case 1:
                    speed = usb_speed::full;

                    break;
                case 2:
                    speed = usb_speed::low;

                    break;
                case 3:
                    speed = usb_speed::high;

                    break;
                case 4:
                    speed = usb_speed::super;

                    break;
                case 5:
                    speed = usb_speed::super_plus;

                    break;
                default:
                    log_value<xhci_logs>("port speed unsupported", value);

                    return false;
                }

                log_value<xhci_logs>("port reset ok", port);

                // USB 2.0 §7.1.7.5: recovery time after a port reset.
                delay_ms(10);

                return true;
            }

            bool stop_endpoint(uint8_t slot) {
                uint64_t       command_address = 0;
                const uint32_t control =
                    trb_type_bits(trb_type::stop_endpoint) |
                    command_endpoint_bits(static_cast<uint8_t>(endpoint_control));

                return enqueue_command(slot, 0, control, command_address) &&
                       wait_command(command_address);
            }

            bool reset_endpoint(uint8_t slot) {
                uint64_t       command_address = 0;
                const uint32_t control =
                    trb_type_bits(trb_type::reset_endpoint) |
                    command_endpoint_bits(static_cast<uint8_t>(endpoint_control));

                return enqueue_command(slot, 0, control, command_address) &&
                       wait_command(command_address);
            }

            bool move_endpoint_dequeue(uint8_t slot) {
                uint64_t       command_address = 0;
                const uint32_t control =
                    trb_type_bits(trb_type::set_dequeue_pointer) |
                    command_endpoint_bits(static_cast<uint8_t>(endpoint_control));

                return enqueue_command(slot, transfer_memory_.physical() | 1u, control,
                                       command_address) &&
                       wait_command(command_address);
            }

            void recover_control_endpoint(uint8_t slot) {
                if (!stop_endpoint(slot))
                    (void) reset_endpoint(slot);

                (void) move_endpoint_dequeue(slot);

                for (unsigned i = 0; i < event_capacity; ++i) {
                    trb event{};

                    if (!next_event(event))
                        break;
                }
            }

            int control_transfer(uint8_t slot, const setup_packet& setup,
                                 uint16_t max_packet_size, uint8_t* buffer,
                                 uint16_t capacity) override {
                transfer_handle handle{};
                auto* const     source =
                    static_cast<uint8_t*>(transfer_memory_.data()) + astia::mm::page_size;
                const uint32_t length = setup.length;

                if (length > astia::mm::page_size || length > capacity ||
                    (length != 0 && buffer == nullptr) ||
                    !control_.submit(setup, length == 0 ? nullptr : source,
                                     length == 0 ? 0
                                                 : transfer_memory_.physical() +
                                                       astia::mm::page_size,
                                     length, max_packet_size, handle))
                    return -22;

                if (length != 0 && (setup.request_type & 0x80u) == 0) {
                    for (unsigned index = 0; index < length; ++index) {
                        source[index] = buffer[index];
                    }
                }

                astia::arch::cpu::store_fence();
                doorbells_.write<uint32_t>(slot * 4, endpoint_control);

                log_value<xhci_logs>(
                    "control request",
                    (static_cast<astia::u64>(setup.request) << 40) |
                        (static_cast<astia::u64>(setup.request_type) << 32) |
                        (static_cast<astia::u64>(setup.value) << 16) |
                        static_cast<astia::u64>(setup.length));

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    trb event{};

                    if (!next_event(event)) {
                        astia::arch::cpu::relax();
                        continue;
                    }

                    if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) !=
                            trb_type::transfer_event ||
                        completion_slot(event) != slot ||
                        event.parameter.get() != control_.status_trb(handle))
                        continue;

                    const int64_t result =
                        control_.complete(handle, completion(event), residual(event))
                            ? control_.result(handle)
                            : -5;
                    if (result < 0) {
                        log_value<xhci_logs>("control transfer failed",
                                             static_cast<astia::u64>(-result));
                        recover_control_endpoint(slot);
                        (void) control_.release(handle);

                        return static_cast<int>(result);
                    }

                    for (unsigned i = 0; i < static_cast<unsigned>(result); ++i) {
                        buffer[i] = source[i];
                    }

                    (void) control_.release(handle);

                    log_value<xhci_logs>("control result",
                                         static_cast<astia::u64>(result));

                    return static_cast<int>(result);
                }

                bool completed = false;

                if (control_.cancel(handle)) {
                    for (unsigned spin = 0; spin < timeout_spins / 16; ++spin) {
                        trb event{};

                        if (!next_event(event)) {
                            astia::arch::cpu::relax();
                            continue;
                        }

                        if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) ==
                                trb_type::transfer_event &&
                            completion_slot(event) == slot) {
                            completed = control_.complete(handle, completion(event),
                                                          residual(event));

                            break;
                        }
                    }
                }

                if (!completed) {
                    recover_control_endpoint(slot);
                    (void) control_.abort(handle, transfer_timeout);
                }

                (void) control_.release(handle);

                xhci_logs::info("control transfer timeout");
                return static_cast<int>(transfer_timeout);
            }

            bool release_slot(uint8_t slot) override {
                const bool disabled = disable_slot(slot);

                store64(static_cast<uint8_t*>(dcbaa_.data()) + slot * 8, 0, 0);
                control_.reset();

                if (!disabled)
                    log_value<xhci_logs>("disable slot failed", slot);

                return disabled;
            }

            bool enumerate(uint8_t port, device_model& result) {
                if (!started_ || enumerating_) {
                    log_value<xhci_logs>("enumeration rejected", port);

                    return false;
                }

                exclusive_scope scope(enumerating_);

                const uint8_t address =
                    next_address_ == 0 || next_address_ > 127 ? 1 : next_address_++;

                const bool success = enumerator_.run(port, address, result);

                log_value<xhci_logs>(success ? "enumeration ok" : "enumeration failed",
                                     port);

                if (!success)
                    log_value<xhci_logs>("enumeration stop phase",
                                         static_cast<astia::u64>(enumerator_.phase()));

                if (success)
                    log_value<xhci_logs>("configuration count",
                                         result.configuration_count);

                return success;
            }

            public:
            int start(astia::hw::pci_device* device) {
                xhci_logs::info("start");

                if (started_ || quarantined_ || device == nullptr || !pci_match(device))
                    return -19;

                const uint64_t bdf = static_cast<uint64_t>(device->bdf.bus) << 16 |
                                     static_cast<uint64_t>(device->bdf.device) << 8 |
                                     static_cast<uint64_t>(device->bdf.function);

                log_value<xhci_logs>("pci bdf", bdf);

                pci_                = device;
                original_command_   = astia::hw::pci_read16(pci_, 0x04);
                bus_master_changed_ = (original_command_ & (1u << 2)) == 0;
                memory_changed_     = (original_command_ & (1u << 1)) == 0;

                if (memory_changed_ &&
                    !astia::hw::pci_write16(
                        pci_, 0x04,
                        static_cast<uint16_t>(original_command_ | (1u << 1)))) {
                    xhci_logs::info("memory space failed");

                    return -19;
                }

                if (!astia::hw::pci_enable_bus_master(pci_)) {
                    xhci_logs::info("bus mastering failed");

                    return rollback_pci(), -19;
                }

                if (pci_->interrupt.msix)
                    original_msix_ = astia::hw::pci_read16(
                        pci_, static_cast<uint16_t>(pci_->interrupt.capability + 2));

                if (!astia::hw::pci_disable_msix(pci_)) {
                    xhci_logs::info("msi-x disable failed");

                    return rollback_pci(), -19;
                }

                msix_modified_ = pci_->interrupt.msix;

                if (!map_bar(*pci_, bar_)) {
                    xhci_logs::info("bar map failed");
                    rollback_pci();
#ifdef ASTIA_USB_TEST_BAR_MAP_FAILURE
                    const uint16_t control = astia::hw::pci_read16(
                        pci_, static_cast<uint16_t>(pci_->interrupt.capability + 2));
                    const uint16_t command = astia::hw::pci_read16(pci_, 0x04);

                    const bool restored =
                        (control & 0xc000u) == (original_msix_ & 0xc000u) &&
                        (command & 4u) == (original_command_ & 4u) &&
                        !pci_->bars[0].mapped_valid;

                    test_logs::info("%s", restored ? "rollback-ok" : "rollback-failed");
#endif
                    return -19;
                }

                const uint64_t mapped = bar_.base();
                const uint64_t size   = bar_.length();

                if (mapped == 0 || size < 0x800) {
                    log_value<xhci_logs>("bar too small", size);

                    return rollback_pci(), -95;
                }

                xhci_logs::info("bar mapped");

                probe_result checked{};
                uint8_t      raw_cap_length = 0;
                uint16_t     raw_version    = 0;
                uint32_t     raw_params1    = 0;
                uint32_t     raw_params2    = 0;
                uint32_t     raw_hccparams  = 0;
                uint32_t     raw_doorbell   = 0;
                uint32_t     raw_runtime    = 0;

                (void) read8(reinterpret_cast<volatile const uint8_t*>(mapped), size, 0,
                             raw_cap_length);
                (void) read16(reinterpret_cast<volatile const uint8_t*>(mapped), size, 2,
                              raw_version);
                (void) read32(reinterpret_cast<volatile const uint8_t*>(mapped), size, 4,
                              raw_params1);
                (void) read32(reinterpret_cast<volatile const uint8_t*>(mapped), size, 8,
                              raw_params2);
                (void) read32(reinterpret_cast<volatile const uint8_t*>(mapped), size,
                              0x10, raw_hccparams);
                (void) read32(reinterpret_cast<volatile const uint8_t*>(mapped), size,
                              0x14, raw_doorbell);
                (void) read32(reinterpret_cast<volatile const uint8_t*>(mapped), size,
                              0x18, raw_runtime);
                log_value<xhci_logs>("cap length/version",
                                     static_cast<uint64_t>(raw_cap_length) |
                                         (static_cast<uint64_t>(raw_version) << 8));
                log_value<xhci_logs>("cap params1", raw_params1);
                log_value<xhci_logs>("cap params2", raw_params2);
                log_value<xhci_logs>("cap hccparams", raw_hccparams);
                log_value<xhci_logs>("cap doorbell", raw_doorbell);
                log_value<xhci_logs>("cap runtime", raw_runtime);

                if (!probe(reinterpret_cast<volatile const uint8_t*>(mapped), size,
                           checked) ||
                    !checked.valid) {
                    log_value<xhci_logs>("probe valid", checked.valid ? 1 : 0);
                    log_value<xhci_logs>("scratchpad buffers",
                                         checked.capabilities.max_scratchpad_buffers);
                    xhci_logs::info("probe failed");

                    return rollback_pci(), -95;
                }

                capabilities_ = checked.capabilities;

                const uint64_t physical_limit =
                    capabilities_.address_64 ? dma::no_physical_limit : dma_32bit_limit;

                xhci_logs::info("probe ok");

                common_    = mmio{reinterpret_cast<volatile void*>(mapped)};
                doorbells_ = mmio{reinterpret_cast<volatile void*>(
                    mapped + capabilities_.doorbell_offset)};
                runtime_   = mmio{reinterpret_cast<volatile void*>(
                    mapped + capabilities_.runtime_offset + 0x20)};

                if (!reset()) {
                    xhci_logs::info("reset failed");
                    (void) stop();

                    return -5;
                }

                xhci_logs::info("reset ok");

                if (!allocate_memory(physical_limit)) {
                    xhci_logs::info("dma failed");
                    (void) stop();

                    return -5;
                }

                log_value<xhci_logs>("cmd ring", command_physical_);
                log_value<xhci_logs>("event ring", event_physical_);
                log_value<xhci_logs>("dcbaa", dcbaa_.physical());

                if (!configure_controller()) {
                    xhci_logs::info("configure failed");
                    (void) stop();

                    return -5;
                }

                started_ = true;

                if (request_irq()) {
                    enable_interrupter();

                    xhci_logs::info("irq enabled");
                }
                else {
                    xhci_logs::info("irq unavailable, polling");
                }

                xhci_logs::info("started");

                return 0;
            }

            bool stop() {
                if (quarantined_)
                    return false;

                stop_service();
                stop_hotplug();
                detach_active();

                deactivate_rndis();
                deactivate_keyboard();

                clear_ports_tried();

                disable_interrupter();
                release_irq();

                if (common_.mapped()) {
                    const uint32_t command = common_.read<uint32_t>(operational(0));

                    common_.write<uint32_t>(
                        operational(0),
                        command & ~(operational_run_stop | (1u << 2) | (1u << 3)));

                    if (!wait_status(status_halted, status_halted)) {
                        // The controller never acknowledged the halt, so its
                        // state and any in-flight DMA are unknowable. Unmapping
                        // the BAR or returning the DMA buffers now would let a
                        // still-running controller write into memory the
                        // allocator may hand out again. Quarantine the device
                        // and retain both until reboot; start() refuses a
                        // quarantined controller.
                        quarantined_ = true;

                        bar_.detach_without_release();

                        abandon_dma();

                        return false;
                    }
                }

                started_ = false;

                rollback_pci();

                pci_ = nullptr;

                interrupt_memory_.release();
                network_memory_.release();
                scratchpad_memory_.release();
                transfer_memory_.release();
                device_context_.release();
                input_memory_.release();
                erst_memory_.release();
                event_memory_.release();
                command_memory_.release();
                dcbaa_.release();

                slot_      = 0;
                common_    = {};
                doorbells_ = {};
                runtime_   = {};

                return true;
            }

            int enumerate_port(uint8_t port, device_model& result) {
                return enumerate(port, result) ? 0 : -95;
            }

            bool start_hotplug() {
                if (!started_ || quarantined_)
                    return false;

                if (!start_service())
                    xhci_logs::info("service coroutine unavailable");

                // A device already present at boot is attached before the first
                // timer tick so an early USB keyboard still works.
                service_hotplug();

                {
                    astia::arch::interrupt_spinlock_guard guard(hotplug_lock_);

                    if (hotplug_running_.load(astia::memory_order::acquire))
                        return true;

                    hotplug_exited_.store(false, astia::memory_order::release);
                    hotplug_running_.store(true, astia::memory_order::release);
                }

                if (!astia::proc::spawn_thread(hotplug_entry, this)) {
                    hotplug_running_.store(false, astia::memory_order::release);
                    hotplug_exited_.store(true, astia::memory_order::release);

                    xhci_logs::info("hotplug thread unavailable");

                    return false;
                }

                hotplug_started_ = true;

                xhci_logs::info("hotplug thread started");

                return true;
            }

#ifdef ASTIA_USB_TEST_MMIO
            // Host-test hooks: drive the event ring without a controller.
            void test_inject_event(unsigned index, const trb& event) {
                static_cast<trb*>(event_memory_.data())[index] = event;
            }

            void test_start_irq() {
                irq_active_.store(true, astia::memory_order::release);
            }

            void test_deliver_irq() {
                interrupt();
            }

            bool test_port_change_pending() const {
                return port_change_pending_.load(astia::memory_order::acquire);
            }

            unsigned test_event_dequeue() const {
                return event_dequeue_;
            }

            bool test_take_event(trb& event) {
                return next_event(event);
            }

            uint64_t test_erdp() const {
                return runtime_.read<uint64_t>(0x18);
            }
#endif

            uint8_t max_ports() const {
                return capabilities_.max_ports;
            }

            astia::net::netdev& rndis_device() {
                return rndis_device_;
            }

            bool rndis_registered() const {
                return rndis_registered_;
            }

            void unregister_rndis() {
                if (!rndis_registered_)
                    return;

                (void) astia::di::current()
                    .resolve<astia::net::registry>()
                    ->unregister_device(rndis_device_);

                rndis_registered_ = false;
            }
        };

        controller controller_instance;
    }

    bool pci_match(const astia::hw::pci_device* device) {
        return device != nullptr && device->class_code == 0x0c &&
               device->subclass == 0x03 && device->programming_interface == 0x30 &&
               device->bar_count != 0 && device->bars[0].present && !device->bars[0].io;
    }

    int pci_capability_probe(astia::hw::pci_device* device, probe_result& result) {
        if (!pci_match(device))
            return -19;

        astia::hw::pci_mmio_region region;

        if (!region.acquire(*device, 0))
            return -19;

        const uint64_t mapped = region.base();
        const uint64_t size   = region.length();

        if (mapped == 0 || size < 0x20)
            return -19;

        const bool valid =
            probe(reinterpret_cast<volatile const uint8_t*>(mapped), size, result);

        (void) region.release();

        if (!valid)
            return -95;

        return -95;
    }

    int enumerate_pci_port(astia::hw::pci_device* device, uint8_t port,
                           device_model& result) {
        const int start_result = controller_instance.start(device);
        if (start_result != 0)
            return start_result;

        return controller_instance.enumerate_port(port, result);
    }
}

namespace astia::usb::xhci {
    namespace {
        /// A class driver for one USB function.  The controller publishes
        /// `usb_function` nodes; these drivers match them and call back into
        /// the controller's setup methods through the node's context.
        class usb_function_driver final : public astia::hw::driver {
            public:
            usb_function_driver(const char* name, astia::hw::usb_function_kind kind,
                                function_protocol protocol)
                : _name(name), _kind(kind), _protocol(protocol) {}

            const char* name() const override {
                return _name;
            }

            bool match(const astia::hw::device_info& device) const override {
                if (device.bus() != astia::hw::bus_kind::usb ||
                    device.type_tag() != astia::hw::usb_function::tag())
                    return false;

                const auto& function =
                    static_cast<const astia::hw::usb_function&>(device);

                if (function.kind() != _kind)
                    return false;

                if (_kind == astia::hw::usb_function_kind::hid)
                    return true;

                // The core publishes the detected protocol in the function
                // argument, so exactly one network driver matches.
                return ((function.argument() >> 8) & 0xffu) ==
                       static_cast<astia::u64>(_protocol);
            }

            astia::core::task<astia::i64> probe(const astia::hw::device_info&) override {
                co_return 0;
            }

            astia::core::task<astia::i64>
            start(const astia::hw::device_info& device) override {
                const auto& function =
                    static_cast<const astia::hw::usb_function&>(device);
                auto* self = static_cast<function_host*>(function.context());

                if (self == nullptr)
                    co_return -ENODEV;

                co_return self->host_start_function(
                    static_cast<int>(_protocol),
                    static_cast<astia::u8>(function.argument() & 0xffu));
            }

            astia::core::task<void> stop(const astia::hw::device_info& device) override {
                stopped(device);
                co_return astia::error_t::enone;
            }

            astia::core::task<void>
            remove(const astia::hw::device_info& device) override {
                stopped(device);
                co_return astia::error_t::enone;
            }

            private:
            void stopped(const astia::hw::device_info& device) {
                const auto& function =
                    static_cast<const astia::hw::usb_function&>(device);

                auto* self = static_cast<function_host*>(function.context());

                if (self != nullptr)
                    self->host_stop_function(static_cast<int>(_protocol));
            }

            const char*                  _name;
            astia::hw::usb_function_kind _kind;
            function_protocol            _protocol;
        };

        // Registration order is the protocol preference for a network
        // function, matching the old RNDIS -> NCM -> ECM try order.
        usb_function_driver rndis_function_driver{
            "usb-rndis", astia::hw::usb_function_kind::network, function_protocol::rndis};
        usb_function_driver ncm_function_driver{
            "usb-ncm", astia::hw::usb_function_kind::network, function_protocol::ncm};
        usb_function_driver ecm_function_driver{
            "usb-ecm", astia::hw::usb_function_kind::network, function_protocol::ecm};
        usb_function_driver hid_function_driver{
            "usb-hid", astia::hw::usb_function_kind::hid, function_protocol::hid};

        class xhci_driver final : public astia::hw::driver {
            public:
            const char* name() const override {
                return "xhci";
            }

            bool match(const astia::hw::device_info& info) const override {
                const auto* pci = astia::hw::pci_device_info::get(info);
                return pci != nullptr && pci_match(&pci->device());
            }

            astia::core::task<astia::i64>
            probe(const astia::hw::device_info& info) override {
                xhci_logs::info("driver probe");
                const auto* pci = astia::hw::pci_device_info::get(info);
                if (pci == nullptr) {
                    xhci_logs::info("probe has no PCI device");

                    co_return -ENODEV;
                }
                auto* stable =
                    astia::di::current().resolve<astia::hw::pci_registry>()->find(
                        pci->device().bdf);
                if (stable == nullptr || controller_instance.start(stable) != 0) {
                    xhci_logs::info("start failed");

                    co_return -ENODEV;
                }

                // Keep the controller bound even when no device is attached:
                // the hotplug worker enumerates ports as they connect.
                if (!controller_instance.start_hotplug())
                    xhci_logs::info("hotplug unavailable");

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

            astia::core::task<bool> selftest() override {
                co_return true;
            }

            astia::core::task<void> remove(const astia::hw::device_info&) override {
                controller_instance.stop();
                (void) co_await astia::net::bus::unbind(
                    controller_instance.rndis_device());
                controller_instance.unregister_rndis();
                co_return astia::error_t::enone;
            }
        };

        xhci_driver driver;
    }
}

namespace {
    // Out of line so the coroutine frame in module_main() below does not hold
    // a lambda type (GCC rejects a no-linkage subobject there).
    astia::i64 register_class_driver(astia::hw::driver& value) {
        astia::hw::driver_handle function_handle{};

        return astia::di::current()
            .resolve<astia::hw::driver_registry>()
            ->register_driver(value, function_handle, astia::hw::kernel_owner,
                              astia::hw::driver_resource_dma |
                                  astia::hw::driver_resource_async);
    }
} // namespace

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    xhci_logs::info("module init");

    // The hotplug worker executes module code from a kernel thread for as long
    // as the controller is bound, so the image must not be unloaded.
    if (!astia::module::make_resident())
        usb_logs::info("module residency unavailable");

    astia::i64 class_error =
        register_class_driver(astia::usb::xhci::rndis_function_driver);
    if (class_error == 0)
        class_error = register_class_driver(astia::usb::xhci::ncm_function_driver);

    if (class_error == 0)
        class_error = register_class_driver(astia::usb::xhci::ecm_function_driver);

    if (class_error == 0)
        class_error = register_class_driver(astia::usb::xhci::hid_function_driver);

    if (class_error != 0) {
        xhci_logs::info("class driver registration failed");

        co_return astia::error_t::eio;
    }

    const int result =
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            astia::usb::xhci::driver, handle, astia::hw::kernel_owner,
            astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
                astia::hw::driver_resource_msix | astia::hw::driver_resource_async);

    log_value<xhci_logs>("driver registration result", static_cast<astia::u64>(result));

    // The PCI EHCI function routes its root ports between itself and the
    // UHCI/OHCI companions, so register it before the port drivers.  The
    // rollback fixture links only this translation unit with an injected xHCI
    // failure, so it skips it.
#ifndef ASTIA_USB_TEST_BAR_MAP_FAILURE
    log_value<xhci_logs>("EHCI PCI driver", static_cast<astia::u64>(
                                                astia::usb::ehci::register_pci_driver()));
#endif

#if defined(ASTIA_USB_EHCI_SUN4I) && !defined(ASTIA_USB_OHCI_TEST)
    // The A10 has no PCI host bridge: its EHCI controllers are platform
    // devices (device tree on hardware, the port's board table on QEMU).
    // Register the matching driver; the platform bus binds it.  The
    // definition is only set for the sun4i port: on the ARMv7 virt target
    // 0x01c14000 is unmapped.  The OHCI QEMU harness skips this so the
    // companion ports stay routed to OHCI.
    log_value<xhci_logs>(
        "EHCI platform driver",
        static_cast<astia::u64>(astia::usb::ehci::register_platform_driver()));
#endif

#if defined(ASTIA_USB_OHCI_SUN4I)
    (void) astia::usb::ohci::probe_sun4i();
#endif

#if defined(ASTIA_USB_MUSB_SUN4I)
    // The A10 OTG controller is MUSB behind the same platform window.  Bring
    // up the peripheral side, enumerate as a CDC-ACM device and service it
    // from the controller's own interrupt line.
    (void) astia::usb::musb::start();
#endif

    // UHCI is an I/O-port controller with its own driver registration; it is
    // a no-op on ports that do not carry it.  The rollback fixture links only
    // this translation unit with an injected xHCI failure, so it skips it.
#ifndef ASTIA_USB_TEST_BAR_MAP_FAILURE
    const int uhci_result = astia::usb::uhci::register_driver();
#else
    const int uhci_result = 0;
#endif

    co_return result == 0 && uhci_result == 0 ? astia::error_t::enone
                                              : astia::error_t::eio;
}
