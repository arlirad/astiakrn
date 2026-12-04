#include "xhci.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timer.hpp>
#include <astia/dev/tty_input.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/usb.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/module.hpp>

#include "hid_keyboard.hpp"
#include "mmio_width.hpp"

#include <new>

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

        constexpr unsigned timeout_spins               = 4000000;
        constexpr unsigned command_ring_capacity       = 16;
        constexpr unsigned transfer_ring_capacity      = 64;
        constexpr unsigned event_capacity              = 32;
        constexpr unsigned endpoint_control            = 1;
        constexpr unsigned operational_run_stop        = 1u;
        constexpr unsigned operational_host_reset      = 1u << 1;
        constexpr unsigned status_halted               = 1u;
        constexpr unsigned status_controller_not_ready = 1u << 11;
        constexpr unsigned port_connected              = 1u;
        constexpr unsigned port_enabled                = 1u << 1;
        constexpr unsigned port_reset                  = 1u << 4;
        constexpr unsigned port_speed_shift            = 10;
        constexpr unsigned context_entries_shift       = 27;
        constexpr unsigned slot_speed_shift            = 20;
        constexpr unsigned slot_port_shift             = 16;
        constexpr unsigned endpoint_type_control       = 4u << 3;
        constexpr unsigned endpoint_type_interrupt_in  = 7u << 3;
        constexpr unsigned endpoint_error_count        = 3u << 1;
        constexpr unsigned address_bsr                 = 1u << 9;
        constexpr uint64_t dma_32bit_limit             = uint64_t{1} << 32;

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
            asm volatile("mfence" ::: "memory");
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

        bool keyboard_tty_put(void*, uint8_t value) {
            return astia::dev::tty_input_write(value);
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

        class controller final : public enumeration_transport {
            astia::hw::pci_device*                             pci_ = nullptr;
            mmio                                               common_{};
            mmio                                               doorbells_{};
            mmio                                               runtime_{};
            capability_snapshot                                capabilities_{};
            dma                                                dcbaa_{};
            dma                                                command_memory_{};
            dma                                                event_memory_{};
            dma                                                erst_memory_{};
            dma                                                input_memory_{};
            dma                                                device_context_{};
            dma                                                transfer_memory_{};
            dma                                                interrupt_memory_{};
            control_transfer_engine<1, transfer_ring_capacity> control_{};
            interrupt_transfer_engine<1>                       interrupt_{};

            enumeration_engine enumerator_{*this};

            bool                       enumerating_      = false;
            unsigned                   command_enqueue_  = 0;
            bool                       command_cycle_    = true;
            unsigned                   event_dequeue_    = 0;
            bool                       event_cycle_      = true;
            uint64_t                   command_physical_ = 0;
            uint64_t                   event_physical_   = 0;
            uint8_t                    next_address_     = 1;
            uint8_t                    slot_             = 0;
            bool                       started_          = false;
            bool                       quarantined_      = false;
            astia::hw::pci_mmio_region bar_{};
            bool                       bus_master_changed_ = false;
            bool                       msix_modified_      = false;
            uint16_t                   original_command_   = 0;
            uint16_t                   original_msix_      = 0;

            astia::core::spinlock keyboard_lock_{};
            hid::input_sink       keyboard_sink_{nullptr, keyboard_tty_put};
            hid::boot_keyboard    keyboard_{};
            uint8_t               keyboard_endpoint_id_     = 0;
            uint16_t              keyboard_packet_size_     = 0;
            uint64_t              keyboard_ring_physical_   = 0;
            uint64_t              keyboard_buffer_physical_ = 0;
            unsigned              keyboard_enqueue_         = 0;
            bool                  keyboard_cycle_           = true;
            transfer_handle       keyboard_transfer_{};
            bool                  keyboard_active_           = false;
            bool                  keyboard_transfer_pending_ = false;
            bool                  keyboard_polling_          = false;
            astia::mm::shptr<astia::hw::usb_device> usb_node_{};

            void abandon_dma() {
                interrupt_memory_.abandon();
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
            }

            uint32_t operational(unsigned offset) const {
                return static_cast<uint32_t>(capabilities_.capability_length) + offset;
            }

            bool wait_status(uint32_t mask, uint32_t expected) const {
                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((common_.read<uint32_t>(operational(4)) & mask) == expected)
                        return true;

                    asm volatile("pause");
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
                       transfer_memory_.physical() + astia::mm::page_size * 2 <=
                           physical_limit &&
                       interrupt_memory_.physical() + astia::mm::page_size * 2 <=
                           physical_limit;
            }

            bool allocate_memory(uint64_t physical_limit) {
                if (!dcbaa_.allocate(1, true, physical_limit) ||
                    !command_memory_.allocate(1, true, physical_limit) ||
                    !event_memory_.allocate(1, true, physical_limit) ||
                    !erst_memory_.allocate(1, true, physical_limit) ||
                    !input_memory_.allocate(1, true, physical_limit) ||
                    !device_context_.allocate(1, true, physical_limit) ||
                    !transfer_memory_.allocate(2, true, physical_limit) ||
                    !interrupt_memory_.allocate(2, true, physical_limit) ||
                    !allocation_below(physical_limit))
                    return false;

                clear_bytes(dcbaa_.data(), astia::mm::page_size);
                clear_bytes(command_memory_.data(), astia::mm::page_size);
                clear_bytes(event_memory_.data(), astia::mm::page_size);
                clear_bytes(erst_memory_.data(), astia::mm::page_size);
                clear_bytes(input_memory_.data(), astia::mm::page_size);
                clear_bytes(device_context_.data(), astia::mm::page_size);
                clear_bytes(transfer_memory_.data(), astia::mm::page_size * 2);
                clear_bytes(interrupt_memory_.data(), astia::mm::page_size * 2);

                command_physical_ = command_memory_.physical();
                event_physical_   = event_memory_.physical();

                keyboard_ring_physical_ = interrupt_memory_.physical();
                keyboard_buffer_physical_ =
                    interrupt_memory_.physical() + astia::mm::page_size;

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

            bool next_event(trb& result) {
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

                runtime_.write<uint64_t>(0x18,
                                         event_physical_ + event_dequeue_ * sizeof(trb));

                return true;
            }

            bool wait_command(uint64_t command_address, uint8_t* slot_result = nullptr) {
                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    trb event{};

                    if (!next_event(event)) {
                        asm volatile("pause");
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
                astia::module::log_u64("usb", "xhci crcr", crcr);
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

                astia::module::log_u64("usb", "xhci enable slot trb", command_address);
                astia::module::log_u64("usb", "xhci enable slot", result);

                return true;
            }

            bool disable_slot(uint8_t slot) {
                uint64_t command_address = 0;

                if (!enqueue_command(slot, 0, trb_type_bits(trb_type::disable_slot),
                                     command_address) ||
                    !wait_command(command_address))
                    return false;

                astia::module::log_u64("usb", "xhci disable slot", slot);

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

                astia::module::log_u64("usb", "xhci address device", slot);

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
                        astia::module::log("usb", "keyboard transfer failed");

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

            bool start_keyboard_polling() {
                const astia::u32 hz = astia::arch::timer_hz();
                if (hz == 0)
                    return false;

                astia::u64 ticks = (static_cast<astia::u64>(hz) + 999u) / 1000u;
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

                    astia::module::log("usb", "keyboard poll unavailable");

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

            void deactivate_keyboard() {
                {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    keyboard_active_           = false;
                    keyboard_polling_          = false;
                    keyboard_transfer_pending_ = false;
                    keyboard_transfer_         = {};
                    keyboard_                  = {};
                    interrupt_                 = {};
                }

                (void) astia::core::detail::quiesce_timer(this);

                detach_usb_node();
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
                    astia::module::log("usb", "keyboard interface unavailable");

                    return -95;
                }

                if (!configure_keyboard_endpoint(slot_, port, device.speed,
                                                 device.descriptor.max_packet_size0,
                                                 *endpoint)) {
                    astia::module::log("usb", "keyboard endpoint unavailable");

                    return -95;
                }

                const setup_packet protocol{0x21, 0x0b, 0, selected->number, 0};

                if (control_transfer(slot_, protocol, device.descriptor.max_packet_size0,
                                     nullptr, 0) < 0) {
                    astia::module::log("usb", "keyboard boot protocol failed");

                    return -95;
                }

                {
                    astia::arch::interrupt_spinlock_guard guard(keyboard_lock_);

                    keyboard_active_ = true;

                    if (!submit_keyboard_transfer_locked()) {
                        keyboard_active_ = false;

                        astia::module::log("usb", "keyboard report submit failed");

                        return -110;
                    }
                }

                if (!start_keyboard_polling())
                    return -110;

                astia::module::log("usb", "keyboard ready");

                static astia::u32 next_usb_identity = 0;
                const astia::u32  identity          = next_usb_identity++;

                char name[astia::hw::node::max_name] = "usb:";

                astia::u32 remaining = identity;

                char     digits[10];
                unsigned digit_count = 0;

                do {
                    digits[digit_count++] = static_cast<char>('0' + remaining % 10);
                    remaining /= 10;
                } while (remaining != 0);

                char* cursor = name + 4;

                while (digit_count != 0) {
                    *cursor++ = digits[--digit_count];
                }

                *cursor = '\0';

                detach_usb_node();

                usb_node_ = astia::hw::make_usb_device(name, identity);

                if (usb_node_ && !astia::hw::usb_bus().add_child(usb_node_))
                    usb_node_ = {};

                astia::module::log("usb", usb_node_ ? "device attached to usb bus"
                                                    : "usb bus attach unavailable");

                return 0;
            }

            private:
            bool reset_port(uint8_t port, usb_speed& speed) override {
                if (port == 0 || port > capabilities_.max_ports)
                    return false;

                const unsigned offset = operational(0x400 + (port - 1) * 0x10);

                uint32_t status = common_.read<uint32_t>(offset);

                if ((status & port_connected) == 0)
                    return false;

                common_.write<uint32_t>(offset, status | port_reset);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    status = common_.read<uint32_t>(offset);

                    if ((status & port_reset) == 0)
                        break;

                    asm volatile("pause");
                }

                if ((status & port_reset) != 0 || (status & port_enabled) == 0)
                    return false;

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
                    return false;
                }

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

                doorbells_.write<uint32_t>(slot * 4, endpoint_control);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    trb event{};

                    if (!next_event(event)) {
                        asm volatile("pause");
                        continue;
                    }

                    if (static_cast<trb_type>((event.control.get() >> 10) & 0x3fu) !=
                            trb_type::transfer_event ||
                        completion_slot(event) != slot)
                        continue;

                    const int64_t result =
                        control_.complete(handle, completion(event), residual(event))
                            ? control_.result(handle)
                            : -5;
                    if (result < 0) {
                        recover_control_endpoint(slot);
                        (void) control_.release(handle);

                        return static_cast<int>(result);
                    }

                    for (unsigned i = 0; i < static_cast<unsigned>(result); ++i) {
                        buffer[i] = source[i];
                    }

                    (void) control_.release(handle);

                    return static_cast<int>(result);
                }

                bool completed = false;

                if (control_.cancel(handle)) {
                    for (unsigned spin = 0; spin < timeout_spins / 16; ++spin) {
                        trb event{};

                        if (!next_event(event)) {
                            asm volatile("pause");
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

                return static_cast<int>(transfer_timeout);
            }

            bool release_slot(uint8_t slot) override {
                const bool disabled = disable_slot(slot);

                store64(static_cast<uint8_t*>(dcbaa_.data()) + slot * 8, 0, 0);
                control_.reset();

                if (!disabled)
                    astia::module::log_u64("usb", "xhci disable slot failed", slot);

                return disabled;
            }

            bool enumerate(uint8_t port, device_model& result) {
                if (!started_ || enumerating_)
                    return false;

                exclusive_scope scope(enumerating_);

                const uint8_t address =
                    next_address_ == 0 || next_address_ > 127 ? 1 : next_address_++;

                return enumerator_.run(port, address, result);
            }

            public:
            int start(astia::hw::pci_device* device) {
                if (started_ || quarantined_ || device == nullptr || !pci_match(device))
                    return -19;

                pci_                = device;
                original_command_   = astia::hw::pci_read16(pci_, 0x04);
                bus_master_changed_ = (original_command_ & (1u << 2)) == 0;

                if (!astia::hw::pci_enable_bus_master(pci_))
                    return rollback_pci(), -19;

                if (pci_->interrupt.msix)
                    original_msix_ = astia::hw::pci_read16(
                        pci_, static_cast<uint16_t>(pci_->interrupt.capability + 2));

                if (!astia::hw::pci_disable_msix(pci_))
                    return rollback_pci(), -19;

                msix_modified_ = pci_->interrupt.msix;

                if (!map_bar(*pci_, bar_)) {
                    rollback_pci();
#ifdef ASTIA_USB_TEST_BAR_MAP_FAILURE
                    const uint16_t control = astia::hw::pci_read16(
                        pci_, static_cast<uint16_t>(pci_->interrupt.capability + 2));
                    const uint16_t command = astia::hw::pci_read16(pci_, 0x04);

                    const bool restored =
                        (control & 0xc000u) == (original_msix_ & 0xc000u) &&
                        (command & 4u) == (original_command_ & 4u) &&
                        !pci_->bars[0].mapped_valid;

                    astia::module::log("usb-test",
                                       restored ? "rollback-ok" : "rollback-failed");
#endif
                    return -19;
                }

                const uint64_t mapped = bar_.base();
                const uint64_t size   = bar_.length();

                if (mapped == 0 || size < 0x800)
                    return rollback_pci(), -95;

                astia::module::log("usb", "xhci bar mapped");

                probe_result checked{};

                if (!probe(reinterpret_cast<volatile const uint8_t*>(mapped), size,
                           checked) ||
                    checked.capabilities.max_scratchpad_buffers != 0 || !checked.valid) {
                    astia::module::log("usb", "xhci probe failed");

                    return rollback_pci(), -95;
                }

                capabilities_ = checked.capabilities;

                const uint64_t physical_limit =
                    capabilities_.address_64 ? dma::no_physical_limit : dma_32bit_limit;

                astia::module::log("usb", "xhci probe ok");

                common_    = mmio{reinterpret_cast<volatile void*>(mapped)};
                doorbells_ = mmio{reinterpret_cast<volatile void*>(
                    mapped + capabilities_.doorbell_offset)};
                runtime_   = mmio{reinterpret_cast<volatile void*>(
                    mapped + capabilities_.runtime_offset + 0x20)};

                if (!reset()) {
                    astia::module::log("usb", "xhci reset failed");
                    (void) stop();

                    return -5;
                }

                astia::module::log("usb", "xhci reset ok");

                if (!allocate_memory(physical_limit)) {
                    astia::module::log("usb", "xhci dma failed");
                    (void) stop();

                    return -5;
                }

                astia::module::log_u64("usb", "xhci cmd ring", command_physical_);
                astia::module::log_u64("usb", "xhci event ring", event_physical_);
                astia::module::log_u64("usb", "xhci dcbaa", dcbaa_.physical());

                if (!configure_controller()) {
                    astia::module::log("usb", "xhci configure failed");
                    (void) stop();

                    return -5;
                }

                started_ = true;

                astia::module::log("usb", "xhci started");

                return 0;
            }

            bool stop() {
                if (quarantined_)
                    return false;

                deactivate_keyboard();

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

            uint8_t max_ports() const {
                return capabilities_.max_ports;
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
                const auto* pci = astia::hw::pci_device_info::get(info);
                if (pci == nullptr)
                    co_return -ENODEV;
                auto* stable = astia::hw::pci_devices().find(pci->device().bdf);
                if (stable == nullptr || controller_instance.start(stable) != 0) {
                    astia::module::log("usb", "xhci start failed");

                    co_return -ENODEV;
                }
                auto* model = new (std::nothrow) device_model{};
                if (model == nullptr) {
                    controller_instance.stop();

                    co_return -ENODEV;
                }
                for (uint8_t port = 1; port <= controller_instance.max_ports(); ++port)
                    if (controller_instance.enumerate_port(port, *model) == 0) {
                        astia::module::log_u64("usb", "xhci port enumerated", port);

                        if (controller_instance.start_keyboard(port, *model) != 0)
                            astia::module::log("usb", "keyboard unavailable");

                        delete model;

                        co_return 0;
                    }
                astia::module::log("usb", "xhci enumeration failed");
                delete model;
                controller_instance.stop();
                co_return -ENODEV;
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
                co_return astia::error_t::enone;
            }
        };

        xhci_driver driver;
    }
}

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::hw::drivers().register_driver(
        astia::usb::xhci::driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_msix | astia::hw::driver_resource_async) == 0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
