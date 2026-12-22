#include "uhci.hpp"

#if defined(__x86_64__) || defined(__i386__)

#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/arch/x86/io.hpp>
#include <astia/atomic.hpp>
#include <astia/core/name.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/blk/partitions.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/dev/polled_irq.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/usb.hpp>
#include <astia/input/device.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>
#include <astia/proc/thread.hpp>

#include "hid_keyboard.hpp"
#include "usb_bus.hpp"
#include "usb_protocol.hpp"

#include <new>

namespace astia::usb::uhci {
    namespace {
        using uhci_logs = astia::log::context<"usb">::child<"uhci">;

        // One USB frame is 1 ms.  The schedule is polled, so this bounds how
        // long a caller waits for the controller to retire a transfer.
        constexpr unsigned transfer_timeout_ms = 200;

        // TD memory is recycled only after the controller has moved past it:
        // the pool rotates and a timed-out transfer quiesces the controller
        // before any slot can be reused.
        constexpr unsigned td_capacity =
            astia::mm::page_size / sizeof(transfer_descriptor);

        // One contiguous DMA allocation split into fixed roles.  The frame
        // list must be 4 KiB aligned, which a page boundary gives for free.
        // The interrupt page holds the persistent interrupt IN TD and its
        // report buffer: unlike the control/bulk pool it is never recycled,
        // because the controller owns it until the device answers.
        constexpr unsigned frame_page     = 0;
        constexpr unsigned queue_page     = 1;
        constexpr unsigned td_page        = 2;
        constexpr unsigned setup_page     = 3;
        constexpr unsigned data_page      = 4;
        constexpr unsigned interrupt_page = 5;
        constexpr unsigned storage_page   = 6;
        constexpr unsigned memory_pages   = 7;

        // Queue slots inside queue_page, 16-byte aligned as the controller
        // requires.  The terminator TD shares the page after the queue heads.
        constexpr unsigned queue_interrupt   = 0;
        constexpr unsigned queue_control     = 1;
        constexpr unsigned queue_bulk        = 2;
        constexpr unsigned queue_stride      = 16;
        constexpr unsigned terminator_offset = 0x30;

        constexpr unsigned interrupt_td_offset     = 0;
        constexpr unsigned interrupt_report_offset = 16;
        constexpr unsigned interrupt_report_bytes  = 8;

        // Mass-storage Bulk-Only Transport staging inside storage_page.
        constexpr uint8_t  mass_storage_class         = 8;
        constexpr uint8_t  mass_storage_subclass_scsi = 6;
        constexpr uint8_t  mass_storage_protocol_bot  = 0x50;
        constexpr uint32_t bot_signature_cbw          = 0x43425355; // "USBC"
        constexpr uint32_t bot_signature_csw          = 0x53425355; // "USBS"
        constexpr unsigned bot_cbw_bytes              = 31;
        constexpr unsigned bot_csw_bytes              = 13;
        constexpr unsigned bot_cbw_offset             = 0;
        constexpr unsigned bot_csw_offset             = 32;
        constexpr unsigned bot_timeout_milliseconds   = 2000;
        constexpr uint8_t  scsi_inquiry               = 0x12;
        constexpr uint8_t  scsi_read_capacity         = 0x25;

        constexpr unsigned data_bytes          = astia::mm::page_size;
        constexpr unsigned max_transfer_tds    = 96;
        constexpr unsigned packets_per_td      = 16;
        constexpr unsigned max_ports           = 8;
        constexpr unsigned controller_capacity = 4;

        // UHCI root ports have no software power switch; power is always on.
        // The reset timing follows the USB 2.0 root-port rules: a connection
        // must be stable for the 100 ms debounce interval before reset, reset
        // is driven for at least 10 ms, and the device gets its recovery time
        // (TRSTRCY) after reset is dropped.
        constexpr unsigned connect_debounce_milliseconds     = 100;
        constexpr unsigned reset_milliseconds                = 20;
        constexpr unsigned reset_recovery_milliseconds       = 10;
        constexpr unsigned set_address_recovery_milliseconds = 2;
        constexpr unsigned reset_eop_microseconds            = 10;

        constexpr unsigned timeout_spins = 4000000;

        constexpr uint16_t pci_command_io_space   = 1u << 0;
        constexpr uint16_t pci_command_bus_master = 1u << 2;

        constexpr const char* controller_names[] = {"usb:uhci0", "usb:uhci1", "usb:uhci2",
                                                    "usb:uhci3"};
        constexpr const char* function_names[]   = {"usb:uhci0:f0", "usb:uhci1:f0",
                                                    "usb:uhci2:f0", "usb:uhci3:f0"};

        void zero_bytes(void* destination, unsigned length) {
            auto* bytes = static_cast<uint8_t*>(destination);

            for (unsigned i = 0; i < length; ++i) {
                bytes[i] = 0;
            }
        }

        void copy_bytes(void* destination, const void* source, unsigned length) {
            auto*       to   = static_cast<uint8_t*>(destination);
            const auto* from = static_cast<const uint8_t*>(source);

            for (unsigned i = 0; i < length; ++i) {
                to[i] = from[i];
            }
        }

        uint32_t be32(const uint8_t* bytes) {
            return (static_cast<uint32_t>(bytes[0]) << 24) |
                   (static_cast<uint32_t>(bytes[1]) << 16) |
                   (static_cast<uint32_t>(bytes[2]) << 8) |
                   static_cast<uint32_t>(bytes[3]);
        }

        void store_le32(uint8_t* bytes, uint32_t value) {
            bytes[0] = static_cast<uint8_t>(value);
            bytes[1] = static_cast<uint8_t>(value >> 8);
            bytes[2] = static_cast<uint8_t>(value >> 16);
            bytes[3] = static_cast<uint8_t>(value >> 24);
        }

        void delay_us(unsigned microseconds) {
            const astia::u32 hz = astia::arch::timer_hz();
            if (hz == 0) {
                for (unsigned spin = 0; spin < microseconds * 8; ++spin) {
                    astia::arch::cpu::relax();
                }

                return;
            }

            const astia::u64 ticks =
                (static_cast<astia::u64>(hz) * microseconds + 999999) / 1000000;
            const astia::u64 deadline =
                astia::arch::timer_ticks() + (ticks == 0 ? 1 : ticks);

            while (astia::arch::timer_ticks() < deadline) {
                astia::arch::cpu::relax();
            }
        }

        void delay_ms(unsigned milliseconds) {
            delay_us(milliseconds * 1000);
        }

        struct transfer_result {
            bool     completed   = false;
            bool     failed      = false;
            unsigned transferred = 0;
        };

        /// One link of a TD chain: what the controller should do and where.
        struct transfer_step {
            uint8_t  pid          = pid_in;
            bool     toggle       = false;
            uint16_t length       = 0;
            uint32_t buffer       = 0;
            bool     short_packet = false;
        };

        class storage_block;

        class controller;

        bool register_storage_block(controller& instance, astia::hw::owner_id owner);
        void unregister_storage_block(controller& instance);

        /// What a root port currently carries, so a disconnect knows what to
        /// tear down.
        enum class port_kind : uint8_t {
            none,
            keyboard,
            storage,
        };

        class controller final : public function_host {
            public:
            void slot(unsigned value) {
                index_ = value;
            }

            unsigned index() const {
                return index_;
            }

            void set_owner(astia::hw::owner_id value) {
                owner_ = value;
            }

            astia::hw::pci_bdf address() const {
                return bdf_;
            }

            bool start(astia::hw::pci_device& device) {
                if (started_)
                    return false;

                pci_ = &device;
                bdf_ = device.bdf;

                if (device.bar_count <= 4 || !device.bars[4].present ||
                    device.bars[4].kind != astia::hw::pci_bar_kind::io ||
                    device.bars[4].size < 0x20 ||
                    device.bars[4].address + device.bars[4].size - 1 > 0xffff) {
                    uhci_logs::error("no usable I/O BAR");

                    pci_ = nullptr;

                    return false;
                }

                port_base_  = static_cast<uint16_t>(device.bars[4].address);
                bar_length_ = device.bars[4].size;

                original_command_   = astia::hw::pci_read16(pci_, 0x04);
                bus_master_changed_ = (original_command_ & pci_command_bus_master) == 0;

                if (!astia::hw::pci_enable_bus_master(pci_)) {
                    uhci_logs::error("bus mastering failed");

                    pci_ = nullptr;

                    return false;
                }

                const uint16_t command = astia::hw::pci_read16(pci_, 0x04);

                if ((command & pci_command_io_space) == 0) {
                    if (!astia::hw::pci_write16(
                            pci_, 0x04,
                            static_cast<uint16_t>(command | pci_command_io_space))) {
                        uhci_logs::error("I/O space enable failed");
                        rollback_pci();

                        return false;
                    }

                    io_space_changed_ = true;
                }

                if (!memory_.allocate(memory_pages, true, uint64_t{1} << 32)) {
                    uhci_logs::error("DMA memory unavailable");
                    rollback_pci();

                    return false;
                }

                if (!reset() || !initialize_schedule() || !start_controller()) {
                    memory_.release();
                    rollback_pci();

                    return false;
                }

                started_ = true;

                uhci_logs::info("controller ready ports=%u", port_count());

                return true;
            }

            bool started() const {
                return started_;
            }

            bool storage_ready() const {
                return storage_ready_;
            }

            /// Marks the storage function gone, waiting for an in-flight BOT
            /// sequence to finish first.  New transfers then fail fast.
            void storage_shutdown() {
                astia::core::spinlock_guard guard(transfer_lock_);

                storage_ready_ = false;
            }

            u64 storage_size_bytes() const {
                return static_cast<u64>(storage_blocks_) * storage_block_bytes_;
            }

            u32 storage_block_size() const {
                return storage_block_bytes_;
            }

            void stop() {
                if (!started_)
                    return;

                stop_hotplug();
                detach_function();
                stop_keyboard();

                // Halt the schedule before the DMA memory behind it goes away.
                write16(reg_command,
                        static_cast<uint16_t>(read16(reg_command) & ~command_run));

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((read16(reg_status) & status_halted) != 0)
                        break;

                    astia::arch::cpu::relax();
                }

                write16(reg_interrupt, 0);
                write16(reg_status, status_write_to_clear);
                memory_.release();
                rollback_pci();

                started_ = false;
            }

            /// Bring one connected root port up and classify what it carries.
            port_kind enumerate_port(unsigned index) {
                const uint16_t status = read_port(index);

                if ((status & port_connected) == 0) {
                    if ((status & port_write_to_clear) != 0)
                        clear_port_changes(index, port_write_to_clear);

                    return port_kind::none;
                }

                bool low_speed = false;

                if (!reset_port(index, low_speed)) {
                    uhci_logs::warning("port %u reset failed", index + 1);

                    ports_[index].tried = true;

                    return port_kind::none;
                }

                uhci_logs::info("port %u enabled speed=%s", index + 1,
                                low_speed ? "low" : "full");

                const port_kind kind =
                    enumerate_device(static_cast<uint8_t>(index + 1), low_speed);

                ports_[index].kind  = kind;
                ports_[index].tried = true;

                if (kind == port_kind::storage && !register_storage_block(*this, owner_))
                    uhci_logs::error("block device registration failed");

                return kind;
            }

            int enumerate_ports() {
                int found = 0;

                const unsigned ports = port_count();

                for (unsigned index = 0; index < ports; ++index) {
                    if (ports_[index].tried)
                        continue;

                    if (enumerate_port(index) != port_kind::none)
                        ++found;
                }

                return found;
            }

            /// Tears down whatever a disconnected port carried.
            void detach_port(unsigned index) {
                if (ports_[index].kind != port_kind::none)
                    uhci_logs::info("port %u detached kind=%u", index + 1,
                                    static_cast<unsigned>(ports_[index].kind));

                if (ports_[index].kind == port_kind::keyboard) {
                    stop_keyboard();
                    detach_function();
                }
                else if (ports_[index].kind == port_kind::storage) {
                    unregister_storage_block(*this);
                }

                ports_[index] = {};
            }

            /// One hotplug pass: acknowledge the port changes, tear down what
            /// left, and enumerate what arrived.
            void service_ports() {
                if (!started_)
                    return;

                const unsigned ports = port_count();

                for (unsigned index = 0; index < ports; ++index) {
                    const uint16_t status  = read_port(index);
                    const uint16_t changes = status & port_write_to_clear;

                    if (changes != 0)
                        clear_port_changes(index, changes);

                    const bool connected      = (status & port_connected) != 0;
                    const bool connect_change = (changes & port_connect_change) != 0;
                    bool       recorded =
                        ports_[index].tried || ports_[index].kind != port_kind::none;

                    // A connect change with the port still connected is a
                    // fast swap: the old record is torn down before the new
                    // enumeration.
                    if (port_event_for(connected, connect_change, recorded) ==
                        port_event::detach) {
                        detach_port(index);

                        recorded = false;
                    }

                    if (port_event_for(connected, false, recorded) ==
                        port_event::enumerate)
                        (void) enumerate_port(index);
                }
            }

            static void hotplug_entry(void* context) {
                auto* self = static_cast<controller*>(context);

                const astia::u32 hz = astia::arch::timer_hz();
                astia::u64       ticks =
                    hz == 0 ? 1 : (static_cast<astia::u64>(hz) + 3) / 4; // 250 ms

                if (ticks == 0)
                    ticks = 1;

                while (self->hotplug_running_.load(astia::memory_order::acquire)) {
                    self->service_ports();

                    const astia::u64 deadline = astia::arch::timer_ticks() + ticks;

                    while (self->hotplug_running_.load(astia::memory_order::acquire) &&
                           astia::arch::timer_ticks() < deadline) {
                        astia::proc::yield();
                    }
                }

                self->hotplug_exited_.store(true, astia::memory_order::release);
            }

            bool start_hotplug() {
                if (!started_)
                    return false;

                hotplug_running_.store(true, astia::memory_order::release);
                hotplug_exited_.store(false, astia::memory_order::release);

                if (!astia::proc::spawn_thread(hotplug_entry, this)) {
                    hotplug_running_.store(false, astia::memory_order::release);
                    hotplug_exited_.store(true, astia::memory_order::release);

                    uhci_logs::info("hotplug thread unavailable");

                    return false;
                }

                hotplug_started_ = true;

                uhci_logs::info("hotplug thread started");

                return true;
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

            int host_start_function(int protocol, uint8_t port) override {
                (void) port;

                // The HID class driver is the only class registered by this
                // module and its protocol enum starts at zero.
                if (protocol != 0)
                    return -95;

                const setup_packet boot_protocol{0x21, 0x0b, 0, active_interface_.number,
                                                 0};
                transfer_result    request =
                    control(active_address_, active_max_packet_, boot_protocol, nullptr,
                            0, false, low_speed_);

                if (!request.completed || request.failed) {
                    uhci_logs::info("boot protocol request failed");

                    return -95;
                }

                // A finite idle rate makes the keyboard produce a report even
                // when its state is unchanged, so a later interrupt poll
                // completes instead of NAKing forever on an idle device.
                const setup_packet set_idle{0x21, 0x0a, static_cast<uint16_t>(10 << 8),
                                            active_interface_.number, 0};
                request = control(active_address_, active_max_packet_, set_idle, nullptr,
                                  0, false, low_speed_);

                if (!request.completed || request.failed) {
                    uhci_logs::info("idle rate request failed");

                    return -95;
                }

                uint8_t            report[8]{};
                const setup_packet get_report{0xa1, 0x01, static_cast<uint16_t>(0x0100),
                                              active_interface_.number, 8};

                request = control(active_address_, active_max_packet_, get_report, report,
                                  8, true, low_speed_);

                if (!request.completed || request.failed || request.transferred < 8) {
                    uhci_logs::info("input report request failed");

                    return -95;
                }

                hid::boot_report decoded{};

                if (hid::decode_boot_report(report, 8, decoded) ==
                    hid::report_status::accepted) {
                    uhci_logs::info("HID report modifiers=%x keys=%x %x %x %x %x %x",
                                    decoded.modifiers, decoded.keys[0], decoded.keys[1],
                                    decoded.keys[2], decoded.keys[3], decoded.keys[4],
                                    decoded.keys[5]);
                }

                // The interrupt endpoint is the steady-state path: register
                // the keyboard with the input core and let the timer-driven
                // poll deliver reports.
                const endpoint_model* interrupt =
                    hid::interrupt_in_endpoint(active_interface_);

                if (interrupt == nullptr ||
                    interrupt->max_packet_size < interrupt_report_bytes ||
                    interrupt->interval == 0) {
                    // The function stays bound: a HID interface without an
                    // interrupt IN endpoint is still usable through control
                    // transfers, it just cannot deliver key events.  Only the
                    // input registration is skipped.
                    uhci_logs::info("HID bound without interrupt endpoint");

                    return 0;
                }

                if (!start_keyboard(*interrupt))
                    return -19;

                return 0;
            }

            void host_stop_function(int protocol) override {
                (void) protocol;

                stop_keyboard();
                detach_function();
            }

            private:
            friend class storage_block;

            // ---- Register access ----
            // UHCI lives in PCI I/O space: every register is a port access,
            // not an MMIO mapping.
            uint8_t read8(uint16_t offset) const {
                return astia::arch::x86::inb(static_cast<uint16_t>(port_base_ + offset));
            }

            void write8(uint16_t offset, uint8_t value) const {
                astia::arch::x86::outb(static_cast<uint16_t>(port_base_ + offset), value);
            }

            uint16_t read16(uint16_t offset) const {
                return astia::arch::x86::inw(static_cast<uint16_t>(port_base_ + offset));
            }

            void write16(uint16_t offset, uint16_t value) const {
                astia::arch::x86::outw(static_cast<uint16_t>(port_base_ + offset), value);
            }

            uint32_t read32(uint16_t offset) const {
                return astia::arch::x86::inl(static_cast<uint16_t>(port_base_ + offset));
            }

            void write32(uint16_t offset, uint32_t value) const {
                astia::arch::x86::outl(static_cast<uint16_t>(port_base_ + offset), value);
            }

            uint16_t read_port(unsigned port) const {
                return read16(
                    static_cast<uint16_t>(reg_port_status + port * port_status_stride));
            }

            void write_port(unsigned port, uint16_t value) const {
                write16(
                    static_cast<uint16_t>(reg_port_status + port * port_status_stride),
                    value);
            }

            unsigned port_count() const {
                unsigned limit =
                    bar_length_ > reg_port_status
                        ? static_cast<unsigned>((bar_length_ - reg_port_status) /
                                                port_status_stride)
                        : 0;
                if (limit > max_ports)
                    limit = max_ports;

                for (unsigned port = 0; port < limit; ++port) {
                    const uint16_t value = read_port(port);

                    // A missing port either lacks the always-one reserved bit
                    // or reads back as all ones / the QEMU disabled pattern.
                    if ((value & port_reserved) == 0 || value == 0xffffu ||
                        value == 0xff7fu)
                        return port;
                }

                return limit;
            }

            void clear_port_changes(unsigned port, uint16_t changes) {
                const uint16_t current = read_port(port);

                // RWC bits clear on a one; everything else is written back
                // unchanged and the reserved high bits stay zero.
                write_port(port, static_cast<uint16_t>((current & ~(port_write_to_clear |
                                                                    port_write_zero)) |
                                                       (changes & port_write_to_clear)));
            }

            // ---- DMA memory ----
            void* page(unsigned index) {
                return static_cast<uint8_t*>(memory_.data()) +
                       index * astia::mm::page_size;
            }

            uint32_t page_physical(unsigned index) {
                return static_cast<uint32_t>(memory_.physical()) +
                       index * static_cast<uint32_t>(astia::mm::page_size);
            }

            uint32_t physical_address(const void* address) {
                return static_cast<uint32_t>(memory_.physical()) +
                       static_cast<uint32_t>(static_cast<const uint8_t*>(address) -
                                             static_cast<const uint8_t*>(memory_.data()));
            }

            queue_head* queue(unsigned slot) {
                return reinterpret_cast<queue_head*>(
                    static_cast<uint8_t*>(page(queue_page)) + slot * queue_stride);
            }

            uint32_t queue_physical(unsigned slot) {
                return page_physical(queue_page) + slot * queue_stride;
            }

            transfer_descriptor* td(unsigned index) {
                return reinterpret_cast<transfer_descriptor*>(
                           static_cast<uint8_t*>(page(td_page))) +
                       index;
            }

            uint32_t td_physical(unsigned index) {
                return page_physical(td_page) +
                       index * static_cast<uint32_t>(sizeof(transfer_descriptor));
            }

            transfer_descriptor* terminator() {
                return reinterpret_cast<transfer_descriptor*>(
                    static_cast<uint8_t*>(page(queue_page)) + terminator_offset);
            }

            uint32_t terminator_physical() {
                return page_physical(queue_page) + terminator_offset;
            }

            uint32_t td_status(unsigned index) {
                volatile const uint32_t* status = &td(index)->status;

                return *status;
            }

            // ---- Persistent interrupt IN TD ----
            // The interrupt queue keeps one TD published for as long as the
            // endpoint is active.  The controller retries a NAKed transfer
            // every frame, so the poll callback only observes retirement and
            // re-publishes; it never waits for the device.
            transfer_descriptor* interrupt_td() {
                return reinterpret_cast<transfer_descriptor*>(
                    static_cast<uint8_t*>(page(interrupt_page)) + interrupt_td_offset);
            }

            uint32_t interrupt_td_physical() {
                return page_physical(interrupt_page) + interrupt_td_offset;
            }

            uint8_t* interrupt_report() {
                return static_cast<uint8_t*>(page(interrupt_page)) +
                       interrupt_report_offset;
            }

            uint32_t interrupt_report_physical() {
                return page_physical(interrupt_page) + interrupt_report_offset;
            }

            uint32_t interrupt_td_status() {
                volatile const uint32_t* status = &interrupt_td()->status;

                return *status;
            }

            void publish_interrupt() {
                fill_transfer_descriptor(
                    *interrupt_td(), link_terminate,
                    make_td_status(interrupt_low_speed_, false, true),
                    make_token(pid_in, interrupt_address_, interrupt_endpoint_,
                               interrupt_state_.toggle, interrupt_report_bytes),
                    interrupt_report_physical());

                astia::arch::cpu::full_fence();

                queue_element(*queue(queue_interrupt)) = interrupt_td_physical();
            }

            /// De-publish the interrupt TD and wait until the controller's own
            /// element update cannot overwrite the termination.
            void unpublish_interrupt() {
                if (!terminate_queue(*queue(queue_interrupt)))
                    uhci_logs::warning("interrupt queue did not terminate");
            }

            /// Terminate a queue's TD chain and wait for the write to stick.
            /// The controller retires a TD before it updates the element
            /// pointer, so a late element write would otherwise re-publish an
            /// old chain after software already cleared it.
            bool terminate_queue(queue_head& head) {
                queue_element(head) = link_terminate;

                unsigned attempts = 0;

                while (terminate_retry(queue_element(head), attempts)) {
                    queue_element(head) = link_terminate;

                    ++attempts;
                }

                return queue_element(head) == link_terminate;
            }

            volatile uint32_t& queue_element(queue_head& head) {
                return *static_cast<volatile uint32_t*>(&head.element);
            }

            // ---- Controller bring-up ----
            bool reset() {
                // HCRESET is only defined while the controller is stopped.
                write16(reg_command, 0);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((read16(reg_status) & status_halted) != 0)
                        break;

                    astia::arch::cpu::relax();
                }

                write16(reg_command, command_reset);

                bool cleared = false;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((read16(reg_command) & command_reset) == 0) {
                        cleared = true;

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                if (!cleared) {
                    uhci_logs::error("reset did not complete");

                    return false;
                }

                delay_ms(10);

                // HCRESET does not clear the suspend, reset and resume bits of
                // the port registers; write them away by hand.
                const unsigned ports = port_count();

                for (unsigned port = 0; port < ports; ++port) {
                    write_port(port, 0);
                }

                write16(reg_interrupt, 0);
                write16(reg_status, status_write_to_clear);

                return true;
            }

            bool initialize_schedule() {
                zero_bytes(page(frame_page), astia::mm::page_size);
                zero_bytes(page(queue_page), astia::mm::page_size);
                zero_bytes(page(td_page), astia::mm::page_size);
                zero_bytes(page(setup_page), astia::mm::page_size);
                zero_bytes(page(data_page), astia::mm::page_size);
                zero_bytes(page(interrupt_page), astia::mm::page_size);

                queue_head* const interrupt = queue(queue_interrupt);
                queue_head* const control   = queue(queue_control);
                queue_head* const bulk      = queue(queue_bulk);

                // Every frame walks the same chain: the interrupt queue,
                // then control, then bulk.  A transfer publishes its TD
                // chain through its queue's element pointer.
                fill_queue_head(*interrupt,
                                link_to_queue_head(queue_physical(queue_control)),
                                link_terminate);
                fill_queue_head(*control, link_to_queue_head(queue_physical(queue_bulk)),
                                link_terminate);
                fill_queue_head(*bulk, link_terminate,
                                link_to_transfer_descriptor(terminator_physical()));

                // Intel PIIX workaround: an inactive dummy TD keeps the
                // controller from misbehaving on an otherwise empty schedule.
                fill_transfer_descriptor(*terminator(), link_terminate, 0,
                                         make_token(pid_in, 0x7f, 0, false, 0), 0);

                auto* frames = static_cast<uint32_t*>(page(frame_page));

                for (unsigned frame = 0; frame < frame_list_entries; ++frame) {
                    frames[frame] = link_to_queue_head(queue_physical(queue_interrupt));
                }

                td_base_ = 0;

                astia::arch::cpu::full_fence();
                write32(reg_frame_list_base, page_physical(frame_page));
                write8(reg_sof_modify, 64);
                write16(reg_frame_number, 0);

                return true;
            }

            bool start_controller() {
                write16(reg_status, status_write_to_clear);

                // Configure flag: use the programmed frame list.  Max packet
                // 64 for the full-speed schedule.  Interrupts stay masked;
                // bring-up is polled.
                write16(reg_command,
                        command_run | command_configure | command_max_packet);
                write16(reg_interrupt, 0);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((read16(reg_status) & status_halted) == 0)
                        return true;

                    astia::arch::cpu::relax();
                }

                uhci_logs::error("controller did not start");

                return false;
            }

            void rollback_pci() {
                if (bus_master_changed_) {
                    (void) astia::hw::pci_disable_bus_master(pci_);

                    bus_master_changed_ = false;
                }

                if (io_space_changed_) {
                    const uint16_t command = astia::hw::pci_read16(pci_, 0x04);

                    (void) astia::hw::pci_write16(
                        pci_, 0x04,
                        static_cast<uint16_t>(command & ~pci_command_io_space));

                    io_space_changed_ = false;
                }

                pci_ = nullptr;
            }

            // ---- Transfers ----
            /// Publish a TD chain on a queue and wait until every TD retires.
            transfer_result execute(queue_head& head, uint8_t address, uint8_t endpoint,
                                    bool low_speed, const transfer_step* steps,
                                    unsigned count,
                                    unsigned timeout_milliseconds = transfer_timeout_ms) {
                transfer_result result{};

                if (count == 0 || count > td_capacity || count > max_transfer_tds)
                    return result;

                const unsigned base = td_base_;

                for (unsigned i = 0; i < count; ++i) {
                    const unsigned index = (base + i) % td_capacity;
                    const bool     last  = i + 1 == count;

                    const uint32_t link =
                        last ? link_terminate
                             : td_physical((base + i + 1) % td_capacity) |
                                   link_depth_first;

                    fill_transfer_descriptor(
                        *td(index), link,
                        make_td_status(low_speed, false,
                                       steps[i].short_packet || steps[i].pid == pid_in),
                        make_token(steps[i].pid, address, endpoint, steps[i].toggle,
                                   steps[i].length),
                        steps[i].buffer);
                }

                td_base_ = (base + count) % td_capacity;

                // The controller reads both the descriptors and the element
                // pointer that publishes them through DMA, so the writes must
                // be visible before it sees the pointer.
                astia::arch::cpu::full_fence();

                queue_element(head) = td_physical(base);

                const astia::u32 hz = astia::arch::timer_hz();
                const astia::u64 deadline =
                    hz != 0
                        ? astia::arch::timer_ticks() +
                              (static_cast<astia::u64>(hz) * timeout_milliseconds + 999) /
                                  1000
                        : 0;

                bool complete = false;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    complete = true;

                    for (unsigned i = 0; i < count; ++i) {
                        if (td_active(td_status((base + i) % td_capacity))) {
                            complete = false;

                            break;
                        }
                    }

                    if (complete)
                        break;

                    if (hz != 0 && astia::arch::timer_ticks() >= deadline)
                        break;

                    astia::arch::cpu::relax();
                }

                astia::arch::cpu::full_fence();

                (void) terminate_queue(head);

                if (!complete) {
                    // The controller may still own the TDs: stop it, wait
                    // for it to halt, and only then let the slots rotate.
                    quarantine(head);

                    return result;
                }

                result.completed = true;

                bool short_seen = false;

                for (unsigned i = 0; i < count; ++i) {
                    const uint32_t status = td_status((base + i) % td_capacity);

                    if (td_failed(status)) {
                        result.failed = true;

                        break;
                    }

                    if (steps[i].pid == pid_setup || steps[i].length == 0 || short_seen)
                        continue;

                    const unsigned actual = actual_length(status);

                    result.transferred += actual;

                    if (actual < steps[i].length)
                        short_seen = true;
                }

                return result;
            }

            void quarantine(queue_head& head) {
                uhci_logs::warning("transfer timed out; resetting schedule");

                write16(reg_command,
                        static_cast<uint16_t>(read16(reg_command) & ~command_run));

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((read16(reg_status) & status_halted) != 0)
                        break;

                    astia::arch::cpu::relax();
                }

                queue_element(head) = link_terminate;

                write16(reg_status, status_write_to_clear);
                write16(reg_command,
                        static_cast<uint16_t>(read16(reg_command) | command_run));
            }

            /// Serialises every user of the shared transfer machinery (TD
            /// pool, setup/data staging pages, queue elements) against the
            /// mass-storage path.  Callers that already hold it use the
            /// `_locked` variants below.
            transfer_result control(uint8_t address, uint16_t max_packet,
                                    const setup_packet& setup, void* buffer,
                                    uint16_t length, bool data_in, bool low_speed) {
                astia::core::spinlock_guard guard(transfer_lock_);

                return control_locked(address, max_packet, setup, buffer, length, data_in,
                                      low_speed);
            }

            transfer_result control_locked(uint8_t address, uint16_t max_packet,
                                           const setup_packet& setup, void* buffer,
                                           uint16_t length, bool data_in,
                                           bool low_speed) {
                transfer_result result{};

                if (length != setup.length || length > data_bytes || max_packet == 0)
                    return result;

                uint8_t* setup_memory = static_cast<uint8_t*>(page(setup_page));

                copy_bytes(setup_memory, &setup, sizeof setup);

                uint8_t* data_memory = static_cast<uint8_t*>(page(data_page));

                if (!data_in && buffer != nullptr && length != 0)
                    copy_bytes(data_memory, buffer, length);

                transfer_step steps[max_transfer_tds];

                unsigned count = 0;

                steps[count++] = {pid_setup, false, 8, physical_address(setup_memory),
                                  false};

                // Every packet gets its own toggle, so a TD carries a whole
                // run of max-sized packets and the next TD continues the
                // sequence where the run ended.
                bool     toggle = true; // DATA1 opens the data stage
                unsigned offset = 0;

                while (offset < length) {
                    unsigned       chunk = length - offset;
                    const unsigned limit =
                        static_cast<unsigned>(max_packet) * packets_per_td;

                    if (chunk > limit)
                        chunk = limit;

                    steps[count++] = {data_in ? pid_in : pid_out, toggle,
                                      static_cast<uint16_t>(chunk),
                                      physical_address(data_memory + offset), false};
                    toggle         = advance_data_toggle(toggle, chunk, max_packet);
                    offset += chunk;
                }

                // A short packet ends an OUT data stage; a final max-sized
                // packet needs an explicit zero-length packet to do that.
                if (!data_in && length != 0 && length % max_packet == 0)
                    steps[count++] = {pid_out, toggle, 0, 0, false};

                const bool status_in = length == 0 || !data_in;

                steps[count++] = {static_cast<uint8_t>(status_in ? pid_in : pid_out),
                                  true, 0, 0, false};

                result =
                    execute(*queue(queue_control), address, 0, low_speed, steps, count);

                if (result.completed && !result.failed && data_in && buffer != nullptr &&
                    length != 0) {
                    unsigned transferred = result.transferred;
                    if (transferred > length)
                        transferred = length;

                    copy_bytes(buffer, data_memory, transferred);
                }

                return result;
            }

            /// One bulk transfer on the bulk queue.  Packets go out one TD at
            /// a time because an IN TD's real length decides the next toggle:
            /// a chained guess would wedge the endpoint after a short packet.
            /// `data` must live in the controller's DMA allocation.
            transfer_result bulk(uint8_t address, uint8_t endpoint, uint16_t max_packet,
                                 bool low_speed, void* data, uint16_t length,
                                 bool data_in, bool& toggle,
                                 unsigned timeout_milliseconds) {
                transfer_result result{};
                auto*           bytes = static_cast<uint8_t*>(data);

                unsigned offset = 0;

                while (offset < length) {
                    unsigned chunk = length - offset;
                    if (chunk > max_packet)
                        chunk = max_packet;

                    transfer_step         step{data_in ? pid_in : pid_out, toggle,
                                       static_cast<uint16_t>(chunk),
                                       physical_address(bytes + offset), true};
                    const transfer_result packet =
                        execute(*queue(queue_bulk), address, endpoint, low_speed, &step,
                                1, timeout_milliseconds);

                    if (!packet.completed || packet.failed)
                        return result;

                    unsigned actual = data_in ? packet.transferred : chunk;
                    if (actual > chunk)
                        actual = chunk;

                    toggle = advance_data_toggle(toggle, actual, max_packet);
                    offset += actual;

                    // A short packet ends the transfer: the device has no
                    // more data for this stage.
                    if (data_in && actual < chunk)
                        break;
                }

                result.completed   = true;
                result.transferred = offset;

                return result;
            }

            // ---- Mass-storage Bulk-Only Transport ----
            uint8_t* bot_cbw() {
                return static_cast<uint8_t*>(page(storage_page)) + bot_cbw_offset;
            }

            uint8_t* bot_csw() {
                return static_cast<uint8_t*>(page(storage_page)) + bot_csw_offset;
            }

            bool clear_endpoint_halt(uint8_t endpoint) {
                const setup_packet    clear{0x02, 0x01, 0, endpoint, 0};
                const transfer_result result =
                    control_locked(storage_address_, storage_max_packet_, clear, nullptr,
                                   0, false, storage_low_speed_);

                return result.completed && !result.failed;
            }

            /// Bulk-Only Mass Storage reset: the class reset request, then the
            /// halt on both bulk pipes cleared so the next command is clean.
            bool bot_reset_recovery() {
                uhci_logs::warning("mass-storage reset recovery");

                const setup_packet    reset{0x21, 0xff, 0, storage_interface_, 0};
                const transfer_result result =
                    control_locked(storage_address_, storage_max_packet_, reset, nullptr,
                                   0, false, storage_low_speed_);

                const bool reset_ok = result.completed && !result.failed;

                // wIndex carries the endpoint address including direction:
                // the bare number would clear the OUT pipe's halt.
                const bool in_ok =
                    clear_endpoint_halt(static_cast<uint8_t>(storage_bulk_in_ | 0x80));
                const bool out_ok = clear_endpoint_halt(storage_bulk_out_);

                // A cleared halt resets that endpoint's toggle to DATA0, and
                // the host side has to follow (Linux usb_reset_endpoint).
                if (in_ok)
                    storage_in_toggle_ = false;

                if (out_ok)
                    storage_out_toggle_ = false;

                return reset_ok && in_ok && out_ok;
            }

            /// One Bulk-Only Transport command: CBW out, optional data stage,
            /// CSW in.  The bulk toggles are per endpoint and persist across
            /// the phases and across commands (USB 2.0 8.6.1); only a
            /// cleared halt re-seeds them.  `transferred` is the data-stage
            /// byte count.
            bool bot_command(const uint8_t* command, unsigned command_length, void* data,
                             unsigned data_length, bool data_in, unsigned& transferred) {
                astia::core::spinlock_guard guard(transfer_lock_);

                return bot_command_locked(command, command_length, data, data_length,
                                          data_in, transferred);
            }

            bool bot_command_locked(const uint8_t* command, unsigned command_length,
                                    void* data, unsigned data_length, bool data_in,
                                    unsigned& transferred) {
                transferred = 0;

                if (command_length == 0 || command_length > 16 ||
                    data_length > data_bytes)
                    return false;

                uint8_t* cbw = bot_cbw();

                zero_bytes(cbw, bot_cbw_bytes);
                store_le32(cbw, bot_signature_cbw);
                store_le32(cbw + 4, ++storage_tag_);
                store_le32(cbw + 8, data_length);

                cbw[12] = data_in ? 0x80 : 0x00;
                cbw[13] = 0; // LUN
                cbw[14] = static_cast<uint8_t>(command_length);

                copy_bytes(cbw + 15, command, command_length);

                transfer_result step =
                    bulk(storage_address_, storage_bulk_out_, storage_bulk_out_max_,
                         storage_low_speed_, cbw, bot_cbw_bytes, false,
                         storage_out_toggle_, bot_timeout_milliseconds);

                if (!step.completed || step.failed || step.transferred != bot_cbw_bytes) {
                    uhci_logs::error("bulk CBW failed");

                    (void) bot_reset_recovery();

                    return false;
                }

                bool stage_ok = true;

                if (data_length != 0 && data != nullptr) {
                    if (data_in) {
                        step = bulk(storage_address_, storage_bulk_in_,
                                    storage_bulk_in_max_, storage_low_speed_,
                                    page(data_page), static_cast<uint16_t>(data_length),
                                    true, storage_in_toggle_, bot_timeout_milliseconds);

                        if (step.completed && !step.failed) {
                            transferred = step.transferred;

                            copy_bytes(data, page(data_page), transferred);
                        }
                    }
                    else {
                        copy_bytes(page(data_page), data, data_length);

                        step = bulk(storage_address_, storage_bulk_out_,
                                    storage_bulk_out_max_, storage_low_speed_,
                                    page(data_page), static_cast<uint16_t>(data_length),
                                    false, storage_out_toggle_, bot_timeout_milliseconds);

                        if (step.completed && !step.failed)
                            transferred = data_length;
                    }

                    stage_ok = step.completed && !step.failed;
                }

                uint8_t* csw = bot_csw();

                zero_bytes(csw, bot_csw_bytes);

                step = bulk(storage_address_, storage_bulk_in_, storage_bulk_in_max_,
                            storage_low_speed_, csw, bot_csw_bytes, true,
                            storage_in_toggle_, bot_timeout_milliseconds);

                if (!step.completed || step.failed || step.transferred != bot_csw_bytes) {
                    uhci_logs::error("bulk CSW failed");

                    (void) bot_reset_recovery();

                    return false;
                }

                const uint32_t signature = le32(csw);
                const uint32_t tag       = le32(csw + 4);
                const uint8_t  status    = csw[12];

                if (signature != bot_signature_csw || tag != storage_tag_) {
                    uhci_logs::error("bulk CSW signature=%x tag=%x",
                                     static_cast<unsigned>(signature),
                                     static_cast<unsigned>(tag));

                    (void) bot_reset_recovery();

                    return false;
                }

                if (status != 0) {
                    uhci_logs::info("bulk command status=%u residue=%u",
                                    static_cast<unsigned>(status),
                                    static_cast<unsigned>(le32(csw + 8)));

                    (void) bot_reset_recovery();

                    return false;
                }

                const uint32_t residue = le32(csw + 8);

                if (data_length != 0 && residue != 0) {
                    // The effective residual is the larger of what the bulk
                    // stage actually left and what the device reports: a
                    // short write is not a success, and an IN stage must not
                    // claim more bytes than the CSW accounts for.
                    const unsigned urb_residue = data_length - transferred;
                    const unsigned effective =
                        residue > urb_residue ? residue : urb_residue;

                    transferred = data_length > effective ? data_length - effective : 0;

                    uhci_logs::info("bulk command residue=%u",
                                    static_cast<unsigned>(residue));

                    if (!data_in) {
                        (void) bot_reset_recovery();

                        return false;
                    }
                }

                if (!stage_ok) {
                    // The data stage failed but the device still produced a
                    // CSW: the pipe state is unknown, so recover before the
                    // next command.
                    (void) bot_reset_recovery();

                    return false;
                }

                return true;
            }

            /// Bring-up commands retry once: a device that just appeared can
            /// answer the first command with a unit-attention failure, and the
            /// failed BOT sequence already reset both pipes.
            bool bot_command_retry(const uint8_t* command, unsigned command_length,
                                   void* data, unsigned data_length, bool data_in,
                                   unsigned& transferred) {
                if (bot_command(command, command_length, data, data_length, data_in,
                                transferred))
                    return true;

                return bot_command(command, command_length, data, data_length, data_in,
                                   transferred);
            }

            bool storage_inquiry() {
                uint8_t command[6]{};

                command[0] = scsi_inquiry;
                command[4] = 36;

                uint8_t inquiry[36]{};

                unsigned transferred = 0;

                if (!bot_command_retry(command, sizeof command, inquiry, sizeof inquiry,
                                       true, transferred) ||
                    transferred < 36)
                    return false;

                // Peripheral qualifier/type: only a directly accessible disk
                // (type 0) is a block device.
                if ((inquiry[0] & 0x1fu) != 0) {
                    uhci_logs::info("mass-storage peripheral type=%u",
                                    static_cast<unsigned>(inquiry[0] & 0x1fu));

                    return false;
                }

                const uint32_t vendor = (static_cast<uint32_t>(inquiry[8]) << 24) |
                                        (static_cast<uint32_t>(inquiry[9]) << 16) |
                                        (static_cast<uint32_t>(inquiry[10]) << 8) |
                                        static_cast<uint32_t>(inquiry[11]);

                uhci_logs::info("mass-storage inquiry vendor=%x",
                                static_cast<unsigned>(vendor));

                return true;
            }

            bool storage_capacity() {
                uint8_t command[10]{};

                command[0] = scsi_read_capacity;

                uint8_t response[8]{};

                unsigned transferred = 0;

                if (!bot_command_retry(command, sizeof command, response, sizeof response,
                                       true, transferred) ||
                    transferred < 8)
                    return false;

                const uint32_t last  = be32(response);
                const uint32_t bytes = be32(response + 4);

                if (last == 0xffffffffu || bytes == 0 || bytes > data_bytes)
                    return false;

                storage_blocks_      = last + 1;
                storage_block_bytes_ = static_cast<uint16_t>(bytes);

                uhci_logs::info("mass-storage blocks=%u block_bytes=%u",
                                static_cast<unsigned>(storage_blocks_),
                                static_cast<unsigned>(bytes));

                return true;
            }

            bool start_storage(uint8_t address, uint16_t max_packet, bool low_speed,
                               const interface_model& interface,
                               const endpoint_model&  bulk_in,
                               const endpoint_model&  bulk_out) {
                storage_address_      = address;
                storage_max_packet_   = max_packet;
                storage_low_speed_    = low_speed;
                storage_interface_    = interface.number;
                storage_bulk_in_      = bulk_in.number;
                storage_bulk_out_     = bulk_out.number;
                storage_bulk_in_max_  = bulk_in.max_packet_size;
                storage_bulk_out_max_ = bulk_out.max_packet_size;
                storage_tag_          = 0;
                storage_ready_        = false;
                storage_in_toggle_    = false;
                storage_out_toggle_   = false;

                if (storage_bulk_in_max_ == 0 || storage_bulk_out_max_ == 0)
                    return false;

                if (!storage_inquiry() || !storage_capacity()) {
                    uhci_logs::error("mass-storage bring-up failed");

                    return false;
                }

                storage_ready_ = true;

#ifdef ASTIA_UHCI_QEMU_TEST
                storage_test_round_trip();
#endif

                return true;
            }

#ifdef ASTIA_UHCI_QEMU_TEST
            /// Test-only: the QEMU harness image is scratch, so write a
            /// pattern to the last sector and read it back through the device
            /// path rather than the block cache.
            void storage_test_round_trip() {
                uint8_t pattern[512]{};
                uint8_t readback[512]{};

                for (unsigned i = 0; i < sizeof pattern; ++i) {
                    pattern[i] = static_cast<uint8_t>(i * 7u + 3u);
                }

                const uint64_t scratch =
                    (static_cast<uint64_t>(storage_blocks_) - 1) * storage_block_bytes_;

                const bool wrote =
                    storage_transfer(pattern, sizeof pattern, scratch, true) ==
                    static_cast<long>(sizeof pattern);
                const bool read =
                    storage_transfer(readback, sizeof readback, scratch, false) ==
                    static_cast<long>(sizeof readback);
                bool same = read;

                for (unsigned i = 0; i < sizeof pattern; ++i) {
                    same = same && readback[i] == pattern[i];
                }

                uhci_logs::info("storage round trip write=%u read=%u same=%u",
                                wrote ? 1u : 0u, read ? 1u : 0u, same ? 1u : 0u);
            }
#endif

            bool storage_command_locked(uint32_t lba, unsigned blocks, void* data,
                                        bool write) {
                if (blocks == 0 || blocks > 0xffffu)
                    return false;

                uint8_t command[10]{};

                make_rw10_command(command, lba, blocks, write);

                const unsigned expected    = blocks * storage_block_bytes_;
                unsigned       transferred = 0;

                return bot_command_locked(command, sizeof command, data, expected, !write,
                                          transferred) &&
                       transferred == expected;
            }

            /// Moves whole blocks through READ(10)/WRITE(10), staging each
            /// run through the DMA page.
            long storage_transfer(void* buffer, unsigned length, uint64_t offset,
                                  bool write) {
                if (!storage_ready_ || storage_block_bytes_ == 0)
                    return -19;

                if (offset % storage_block_bytes_ != 0 ||
                    length % storage_block_bytes_ != 0)
                    return -22;

                // One BOT sequence at a time: the staging page, the bulk queue
                // head and the TD pool are shared by every caller, including
                // the partition scan that runs during registration.
                astia::core::spinlock_guard guard(transfer_lock_);

                // Shutdown may have run while this caller waited for the lock.
                if (!storage_ready_)
                    return -19;

                const unsigned chunk_bytes =
                    (data_bytes / storage_block_bytes_) * storage_block_bytes_;

                auto* bytes = static_cast<uint8_t*>(buffer);

                unsigned done = 0;

                while (done < length) {
                    unsigned chunk = length - done;
                    if (chunk > chunk_bytes)
                        chunk = chunk_bytes;

                    const uint64_t lba64 = (offset + done) / storage_block_bytes_;
                    if (lba64 > 0xffffffffu)
                        return -22;

                    const uint32_t lba = static_cast<uint32_t>(lba64);

                    if (!storage_command_locked(lba, chunk / storage_block_bytes_,
                                                bytes + done, write))
                        return -5;

                    done += chunk;
                }

                return static_cast<long>(done);
            }

            // ---- Ports ----
            bool reset_port(unsigned port, bool& low_speed) {
                uint16_t status = read_port(port);

                if ((status & port_connected) == 0)
                    return false;

                // USB 2.0 7.1.7.3: a connection is only trusted after it has
                // been stable for the debounce interval.
                delay_ms(connect_debounce_milliseconds);

                status = read_port(port);

                if ((status & port_connected) == 0)
                    return false;

                low_speed = (status & port_low_speed) != 0;

                // There is no port power switch to sequence on UHCI: the
                // controller powers its ports as soon as it is running, so
                // there is no power-good delay to wait out here.
                write_port(port, static_cast<uint16_t>(
                                     (status & ~(port_write_to_clear | port_write_zero)) |
                                     port_reset));

                delay_ms(reset_milliseconds);

                status = read_port(port);

                // Drop reset and give the controller time to send the EOP.
                write_port(port, static_cast<uint16_t>(
                                     (status & ~(port_write_to_clear | port_write_zero)) &
                                     ~port_reset));
                delay_us(reset_eop_microseconds);

                // Reset raises connect and enable changes; clear them
                // before the port is enabled.
                clear_port_changes(port, port_write_to_clear);

                // The device needs its recovery interval before it is
                // addressed, and the port is only enabled afterwards.
                delay_ms(reset_recovery_milliseconds);

                status = read_port(port);

                write_port(port, static_cast<uint16_t>(
                                     (status & ~(port_write_to_clear | port_write_zero)) |
                                     port_enabled));

                status = read_port(port);

                return (status & port_enabled) != 0;
            }

            // ---- Enumeration ----
            uint8_t allocate_address() {
                const uint8_t address = next_address_;

                next_address_ = address == 127 ? 1 : static_cast<uint8_t>(address + 1);

                return address;
            }

            port_kind enumerate_device(uint8_t port, bool low_speed) {
                const usb_speed speed = low_speed ? usb_speed::low : usb_speed::full;

                uint8_t         descriptor[8]{};
                uint16_t        max_packet = 8;
                transfer_result result     = control(
                    0, max_packet, get_descriptor_request(descriptor_device, 0, 8),
                    descriptor, 8, true, low_speed);

                if (!result.completed || result.failed || result.transferred < 8 ||
                    descriptor[1] != descriptor_device ||
                    !valid_packet_size0(descriptor[7], speed)) {
                    uhci_logs::error("device descriptor read failed");

                    return port_kind::none;
                }

                max_packet = descriptor[7];

                const uint8_t address = allocate_address();

                result = control(0, max_packet, set_address_request(address), nullptr, 0,
                                 false, low_speed);

                if (!result.completed || result.failed) {
                    uhci_logs::error("set address failed");

                    return port_kind::none;
                }

                // The device needs a recovery interval before it answers at
                // its new address.
                delay_ms(set_address_recovery_milliseconds);

                uint8_t           device_bytes[18]{};
                device_descriptor device{};

                result = control(address, max_packet,
                                 get_descriptor_request(descriptor_device, 0, 18),
                                 device_bytes, 18, true, low_speed);

                if (!result.completed || result.failed ||
                    !parse_device_descriptor(device_bytes, 18, device, speed)) {
                    uhci_logs::error("device descriptor parse failed");

                    return port_kind::none;
                }

                max_packet = device.max_packet_size0;

                uint8_t header[9]{};

                result = control(address, max_packet,
                                 get_descriptor_request(descriptor_configuration, 0, 9),
                                 header, 9, true, low_speed);

                if (!result.completed || result.failed || result.transferred < 9 ||
                    header[1] != descriptor_configuration) {
                    uhci_logs::error("configuration header failed");

                    return port_kind::none;
                }

                const uint16_t total = le16(header + 2);

                if (total < 9 || total > data_bytes) {
                    uhci_logs::error("configuration length %u unsupported", total);

                    return port_kind::none;
                }

                // The parsed model is large; the boot thread's kernel stack is
                // 64 KiB, so keep it in module BSS instead of a stack frame.
                static uint8_t             configuration_bytes[data_bytes];
                static configuration_model configuration{};

                zero_bytes(configuration_bytes, data_bytes);

                result =
                    control(address, max_packet,
                            get_descriptor_request(descriptor_configuration, 0, total),
                            configuration_bytes, total, true, low_speed);

                if (!result.completed || result.failed ||
                    !parse_configuration_descriptor(configuration_bytes, total,
                                                    configuration)) {
                    uhci_logs::error("configuration parse failed");

                    return port_kind::none;
                }

                result = control(address, max_packet,
                                 set_configuration_request(configuration.value), nullptr,
                                 0, false, low_speed);

                if (!result.completed || result.failed) {
                    uhci_logs::error("set configuration failed");

                    return port_kind::none;
                }

                uhci_logs::info("device configured interfaces=%u",
                                configuration.interface_descriptors);

                active_address_    = address;
                active_max_packet_ = max_packet;
                low_speed_         = low_speed;

                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (!hid::is_boot_keyboard(item))
                        continue;

                    active_interface_ = item;

                    if (!publish_hid_function(port, item)) {
                        uhci_logs::error("HID function publish failed");

                        detach_function();

                        return port_kind::none;
                    }

                    if (!bind_function()) {
                        uhci_logs::error("HID class bind failed");

                        detach_function();

                        return port_kind::none;
                    }

                    uhci_logs::info("HID class bound interface=%u", item.number);

                    return port_kind::keyboard;
                }

                // Mass storage: bring the bulk-only transport up and expose
                // the disk through the block layer.
                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (item.interface_class != mass_storage_class ||
                        item.interface_subclass != mass_storage_subclass_scsi ||
                        item.interface_protocol != mass_storage_protocol_bot)
                        continue;

                    const endpoint_model* bulk_in  = nullptr;
                    const endpoint_model* bulk_out = nullptr;

                    for (unsigned e = 0; e < item.endpoint_count; ++e) {
                        const endpoint_model& endpoint = item.endpoints[e];

                        if (endpoint.type != transfer_type::bulk)
                            continue;

                        if (endpoint.in && bulk_in == nullptr)
                            bulk_in = &endpoint;
                        else if (!endpoint.in && bulk_out == nullptr)
                            bulk_out = &endpoint;
                    }

                    if (bulk_in == nullptr || bulk_out == nullptr)
                        continue;

                    if (start_storage(address, max_packet, low_speed, item, *bulk_in,
                                      *bulk_out)) {
                        uhci_logs::info("mass-storage ready");

                        return port_kind::storage;
                    }

                    return port_kind::none;
                }

                uhci_logs::info("no class driver for the attached device");

                return port_kind::none;
            }

            // ---- USB function publication and class binding ----
            void detach_function() {
                if (active_function_.valid()) {
                    (void) astia::hw::drivers().unbind_sync(active_function_);

                    active_function_ = {};
                }

                if (function_node_) {
                    function_node_->detach();

                    function_node_ = {};
                }

                if (usb_node_) {
                    usb_node_->detach();

                    usb_node_ = {};
                }
            }

            bool publish_hid_function(uint8_t port, const interface_model& item) {
                detach_function();

                if (index_ >= controller_capacity)
                    return false;

                usb_node_ = astia::hw::make_usb_device(controller_names[index_],
                                                       next_usb_identity_++);

                if (!usb_node_ || !usb_bus().add_child(usb_node_)) {
                    usb_node_ = {};

                    return false;
                }

                function_node_ = astia::hw::make_usb_function(
                    function_names[index_], usb_node_->identity(),
                    astia::hw::usb_function_kind::hid);
                if (!function_node_) {
                    detach_function();

                    return false;
                }

                // Store the function_host subobject, not the most-derived
                // controller: class drivers cast the opaque context straight
                // to function_host* and a secondary base needs the
                // adjustment.
                function_node_->context(static_cast<function_host*>(this));
                function_node_->argument(static_cast<astia::u64>(port));

                function_node_->interface_class    = item.interface_class;
                function_node_->interface_subclass = item.interface_subclass;
                function_node_->interface_protocol = item.interface_protocol;

                if (!usb_node_->add_child(function_node_)) {
                    function_node_ = {};

                    detach_function();

                    return false;
                }

                return true;
            }

            bool bind_function() {
                active_function_ = {};

                if (!function_node_)
                    return false;

                astia::mm::shptr<astia::hw::device_info> candidate(function_node_);

                // module_main runs on the boot thread before there is a
                // process, so the thread-context adapter cannot be used
                // (-ESRCH).  The class driver's start path is synchronous,
                // so drive the binding coroutine here directly.
                auto operation = astia::hw::drivers().bind_device(
                    static_cast<astia::mm::shptr<astia::hw::device_info>&&>(candidate),
                    active_function_);

                unsigned spins = 0;

                while (!operation.done() && operation.resume() && ++spins < 1000000) {
                }

                if (!operation.done()) {
                    uhci_logs::error("bind did not finish");

                    return false;
                }

                const astia::i64* bound = operation.value();

                if (bound == nullptr || *bound != 0) {
                    uhci_logs::error("bind result=%d",
                                     bound != nullptr ? static_cast<int>(*bound) : -1);

                    return false;
                }

                return true;
            }

            // ---- Steady-state HID interrupt polling ----
            static bool keyboard_input_put(void* context, astia::input::key_event event) {
                auto* self = static_cast<controller*>(context);

                return astia::input::submit(self->keyboard_input_, event);
            }

            static void keyboard_input_reset(void* context) {
                auto* self = static_cast<controller*>(context);

                astia::input::reset_device(self->keyboard_input_);
            }

            static void interrupt_poll_entry(void* context) {
                static_cast<controller*>(context)->poll_interrupt();
            }

            /// Runs from the timer tick: it reads the retired TD status,
            /// copies one report and feeds the input sink.  No port I/O and no
            /// waiting.  start_keyboard()/stop_keyboard() quiesce this
            /// callback before touching the state it uses, so it takes no
            /// lock.
            void poll_interrupt() {
                if (!interrupt_active_)
                    return;

                const interrupt_action action = interrupt_state_.step(
                    interrupt_td_status(), interrupt_max_packet_, interrupt_report_bytes);

                switch (action) {
                case interrupt_action::wait:
                    return;
                case interrupt_action::report:
                    deliver_interrupt_report();

                    return;
                case interrupt_action::retry:
                    // The failed transfer keeps its toggle: the device never
                    // acknowledged the packet.  Re-arm the TD so one transient
                    // error does not kill keyboard input.
                    unpublish_interrupt();
                    publish_interrupt();

                    return;
                case interrupt_action::give_up:
                    // The poll timer cannot quiesce itself from its own
                    // callback: it stays armed and keeps firing every
                    // interval, but this function returns at the active check
                    // above until host_stop_function() stops it.  A stall is
                    // final here because clearing the endpoint halt needs a
                    // control transfer this context cannot issue.
                    uhci_logs::warning(
                        "interrupt endpoint given up status=%x failures=%u",
                        static_cast<unsigned>(interrupt_state_.last_status),
                        interrupt_state_.failures);

                    // Forget the held-key picture: the endpoint is halted, so
                    // the next report after a restart cannot be diffed
                    // against the old one.  Modifiers survive the device
                    // reset in the input core, so release them first.
                    keyboard_.release_modifiers(keyboard_sink_);

                    if (keyboard_input_.valid())
                        astia::input::reset_device(keyboard_input_);

                    keyboard_ = {};

                    interrupt_active_ = false;

                    unpublish_interrupt();

                    return;
                }
            }

            void deliver_interrupt_report() {
                astia::arch::cpu::full_fence();

                const unsigned length = interrupt_state_.length;

                hid::boot_report decoded{};

                const bool accepted =
                    hid::decode_boot_report(interrupt_report(), length, decoded) ==
                    hid::report_status::accepted;
                bool pressed = decoded.modifiers != 0;

                for (uint8_t usage : decoded.keys) {
                    pressed = pressed || usage != 0;
                }

                // Idle reports repeat the empty state every interval; only a
                // real key state is worth a log line.
                if (accepted && pressed)
                    uhci_logs::info(
                        "interrupt report modifiers=%x keys=%x %x %x %x %x %x",
                        decoded.modifiers, decoded.keys[0], decoded.keys[1],
                        decoded.keys[2], decoded.keys[3], decoded.keys[4],
                        decoded.keys[5]);

                (void) keyboard_.receive(interrupt_report(), length, keyboard_sink_);

                unpublish_interrupt();
                publish_interrupt();
            }

            bool start_keyboard(const endpoint_model& endpoint) {
                stop_keyboard();

                if (!keyboard_input_.valid())
                    keyboard_input_ = astia::input::open_device();
                else
                    astia::input::reset_device(keyboard_input_);

                if (!keyboard_input_.valid()) {
                    uhci_logs::info("input device unavailable");

                    return false;
                }

                keyboard_             = {};
                interrupt_address_    = active_address_;
                interrupt_endpoint_   = endpoint.number;
                interrupt_max_packet_ = endpoint.max_packet_size;
                interrupt_low_speed_  = low_speed_;

                interrupt_state_.reset();

                interrupt_active_ = true;

                publish_interrupt();

                polled_.configure(interrupt_poll_entry, this);

                const unsigned interval = endpoint.interval == 0 ? 10 : endpoint.interval;

                if (!polled_.start(interval)) {
                    uhci_logs::info("interrupt polling unavailable");

                    interrupt_active_ = false;

                    unpublish_interrupt();
                    astia::input::close_device(keyboard_input_);

                    keyboard_input_ = {};

                    return false;
                }

                uhci_logs::info("interrupt polling started interval=%u", interval);

#ifdef ASTIA_UHCI_QEMU_TEST
                // Test-only busy-wait.  The QEMU runtime fixture exits as soon
                // as the probe returns and runs with interrupts disabled
                // afterwards, so this is the only window in which the
                // timer-driven poll and the hotplug worker can execute.  The
                // harness injects a held key or a disk replug during it.
                delay_ms(3000);
#endif

                return true;
            }

            /// Quiesces the poll callback before releasing anything it uses;
            /// safe to call when polling never started.
            void stop_keyboard() {
                polled_.stop();

                if (interrupt_active_) {
                    unpublish_interrupt();

                    interrupt_active_ = false;
                }

                if (keyboard_input_.valid()) {
                    astia::input::close_device(keyboard_input_);

                    keyboard_input_ = {};
                }

                keyboard_ = {};
            }

            astia::hw::pci_device*                    pci_ = nullptr;
            astia::hw::pci_bdf                        bdf_{};
            uint16_t                                  port_base_          = 0;
            uint64_t                                  bar_length_         = 0;
            unsigned                                  index_              = 0;
            bool                                      started_            = false;
            uint16_t                                  original_command_   = 0;
            bool                                      bus_master_changed_ = false;
            bool                                      io_space_changed_   = false;
            astia::mm::dma_buffer                     memory_{};
            unsigned                                  td_base_      = 0;
            uint8_t                                   next_address_ = 1;
            astia::mm::shptr<astia::hw::usb_device>   usb_node_{};
            astia::mm::shptr<astia::hw::usb_function> function_node_{};
            astia::hw::device_handle                  active_function_{};
            interface_model                           active_interface_{};
            uint8_t                                   active_address_    = 0;
            uint16_t                                  active_max_packet_ = 8;
            bool                                      low_speed_         = false;
            astia::u32                                next_usb_identity_ = 0;
            astia::dev::polled_irq                    polled_{};
            astia::input::device_handle               keyboard_input_{};
            astia::input::event_sink keyboard_sink_{this, keyboard_input_put,
                                                    keyboard_input_reset};
            hid::boot_keyboard       keyboard_{};
            uint8_t                  interrupt_address_    = 0;
            uint8_t                  interrupt_endpoint_   = 0;
            uint16_t                 interrupt_max_packet_ = 0;
            bool                     interrupt_low_speed_  = false;
            interrupt_state          interrupt_state_{};
            bool                     interrupt_active_     = false;
            uint8_t                  storage_interface_    = 0;
            uint8_t                  storage_address_      = 0;
            uint8_t                  storage_bulk_in_      = 0;
            uint8_t                  storage_bulk_out_     = 0;
            uint16_t                 storage_bulk_in_max_  = 0;
            uint16_t                 storage_bulk_out_max_ = 0;
            uint16_t                 storage_max_packet_   = 8;
            uint16_t                 storage_block_bytes_  = 512;
            uint32_t                 storage_blocks_       = 0;
            uint32_t                 storage_tag_          = 0;
            bool                     storage_low_speed_    = false;
            bool                     storage_ready_        = false;
            bool                     storage_in_toggle_    = false;
            bool                     storage_out_toggle_   = false;
            astia::hw::owner_id      owner_{};
            astia::core::spinlock    transfer_lock_{};

            struct port_record {
                port_kind kind  = port_kind::none;
                bool      tried = false;
            };

            port_record         ports_[max_ports]{};
            astia::atomic<bool> hotplug_running_{false};
            astia::atomic<bool> hotplug_exited_{false};
            bool                hotplug_started_ = false;
        };

        /// Block device over the UHCI mass-storage function.
        class storage_block final : public astia::dev::blk::blkdev {
            public:
            explicit storage_block(controller& owner)
                : blkdev("usbstor", owner.storage_size_bytes(),
                         owner.storage_block_size()),
                  owner_(owner) {}

            void bind_partitions(astia::dev::blk::partition_set* value) {
                partitions_ = value;
            }

            long ioctl(astia::u64 request, void* argp, astia::usz size) override {
                (void) argp;
                (void) size;

                if (request == astia::dev::blk::ioctl_blk_scan)
                    return partitions_ != nullptr && partitions_->rescan() ? 0 : -EIO;

                return -ENOTTY;
            }

            protected:
            long read_blocks(void* buffer, astia::u32 length,
                             astia::u64 offset) override {
                return owner_.storage_transfer(buffer, length, offset, false);
            }

            long write_blocks(const void* buffer, astia::u32 length,
                              astia::u64 offset) override {
                return owner_.storage_transfer(const_cast<void*>(buffer), length, offset,
                                               true);
            }

            private:
            controller&                     owner_;
            astia::dev::blk::partition_set* partitions_ = nullptr;
        };

        /// One registered mass-storage disk per controller slot.
        struct storage_registration {
            astia::mm::shptr<storage_block>           block{};
            astia::mm::shptr<astia::dev::device_file> file{};
            astia::fs::device_node_handle             node{};
            astia::dev::blk::partition_set            partitions{};
            char                                      path[16]{};
        };

        storage_registration storage_registrations[controller_capacity]{};

        bool register_storage_block(controller& instance, astia::hw::owner_id owner) {
            const unsigned index = instance.index();

            if (index >= controller_capacity || storage_registrations[index].block)
                return false;

            astia::mm::shptr<storage_block> block =
                astia::mm::share<storage_block>(instance);
            if (!block) {
                uhci_logs::error("block allocation failed");

                return false;
            }

            astia::mm::shptr<astia::dev::device>      owner_ref = block;
            astia::mm::shptr<astia::dev::device_file> file =
                astia::dev::make_device_file(owner_ref, owner);

            if (!file) {
                uhci_logs::error("block device file failed");

                return false;
            }

            char path[16]{};

            if (!astia::core::name::name_number_increment(path, sizeof path,
                                                          "/dev/usbstor%")) {
                uhci_logs::error("block device name exhausted");

                return false;
            }

            astia::fs::device_node_descriptor node{};

            node.name        = path + 5;
            node.node        = file;
            node.type        = astia::fs::file_type::block;
            node.permissions = astia::fs::default_block_device_permissions;

            astia::fs::device_node_handle handle{};

            if (astia::fs::register_device_node(node, handle) < 0) {
                uhci_logs::error("block device node failed %s", path);

                return false;
            }

            if (!storage_registrations[index].partitions.publish(*block, path + 5,
                                                                 owner)) {
                uhci_logs::error("block partition publish failed %s", path);

                (void) astia::fs::unregister_device_node(handle);

                return false;
            }

            block->bind_partitions(&storage_registrations[index].partitions);

            storage_registration& entry = storage_registrations[index];

            entry.block = block;
            entry.file  = file;
            entry.node  = handle;

            copy_bytes(entry.path, path, sizeof path);

            uhci_logs::info("block device registered %s partitions=%u",
                            static_cast<const char*>(path),
                            static_cast<unsigned>(entry.partitions.count()));

            return true;
        }

        void unregister_storage_block(controller& instance) {
            const unsigned index = instance.index();

            if (index >= controller_capacity || !storage_registrations[index].block)
                return;

            storage_registration& entry = storage_registrations[index];

            // Drain an in-flight BOT transfer (the transfer lock is held for
            // the whole sequence) and refuse new ones before the node goes
            // away.
            instance.storage_shutdown();

            entry.partitions.withdraw();
            (void) astia::fs::unregister_device_node(entry.node);

            entry.node = {};

            entry.file->detach();

            entry.file  = {};
            entry.block = {};
        }

        bool pci_match(const astia::hw::pci_device* device) {
            return device != nullptr && device->class_code == 0x0c &&
                   device->subclass == 0x03 && device->programming_interface == 0x00 &&
                   device->bar_count > 4 && device->bars[4].present &&
                   device->bars[4].kind == astia::hw::pci_bar_kind::io &&
                   device->bars[4].size >= 0x20 &&
                   device->bars[4].address + device->bars[4].size - 1 <= 0xffff;
        }

        // The controller instances live in module BSS: a class binding
        // stores a function_host pointer in the USB topology that outlives
        // the probe call.  module_main marks the image resident, so the
        // storage cannot be unloaded while a binding exists.
        alignas(controller) unsigned char controller_storage[controller_capacity]
                                                            [sizeof(controller)];
        controller* controller_instances[controller_capacity]{};

        controller* acquire_controller() {
            for (unsigned index = 0; index < controller_capacity; ++index) {
                if (controller_instances[index] == nullptr) {
                    controller_instances[index] =
                        new (controller_storage[index]) controller;

                    controller_instances[index]->slot(index);

                    return controller_instances[index];
                }

                if (!controller_instances[index]->started()) {
                    controller_instances[index]->slot(index);

                    return controller_instances[index];
                }
            }

            return nullptr;
        }

        controller* find_controller(astia::hw::pci_bdf address) {
            for (unsigned index = 0; index < controller_capacity; ++index) {
                controller* instance = controller_instances[index];

                if (instance != nullptr && instance->address() == address)
                    return instance;
            }

            return nullptr;
        }

        class uhci_driver final : public astia::hw::driver {
            public:
            const char* name() const override {
                return "uhci";
            }

            bool match(const astia::hw::device_info& info) const override {
                const auto* pci = astia::hw::pci_device_info::get(info);

                return pci != nullptr && pci_match(&pci->device());
            }

            astia::core::task<astia::i64>
            probe(const astia::hw::device_info& info) override {
                uhci_logs::info("driver probe");

                const auto* pci = astia::hw::pci_device_info::get(info);
                if (pci == nullptr)
                    co_return -19;

                auto* stable = astia::hw::pci_devices().find(pci->device().bdf);
                if (stable == nullptr)
                    co_return -19;

                controller* instance = acquire_controller();
                if (instance == nullptr) {
                    uhci_logs::info("no controller slot");

                    co_return -16;
                }

                // The hotplug worker registers storage later, in this owner's
                // name.
                instance->set_owner(owner());

                if (!instance->start(*stable)) {
                    uhci_logs::info("start failed");

                    co_return -19;
                }

                const int found = instance->enumerate_ports();

                if (!instance->start_hotplug())
                    uhci_logs::info("hotplug unavailable");

#ifdef ASTIA_UHCI_QEMU_TEST
                // Test-only busy-wait: the runtime fixture exits as soon as
                // the probe returns, so this is the only window in which the
                // hotplug worker can be driven by the QEMU monitor.
                delay_ms(1500);
#endif

                uhci_logs::info("enumeration finished devices=%d", found);

                co_return 0;
            }

            astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
                co_return 0;
            }

            astia::core::task<void> stop(const astia::hw::device_info&) override {
                co_return astia::error_t::enone;
            }

            astia::core::task<void> remove(const astia::hw::device_info& info) override {
                const auto* pci = astia::hw::pci_device_info::get(info);

                if (pci != nullptr) {
                    controller* instance = find_controller(pci->device().bdf);
                    if (instance != nullptr) {
                        unregister_storage_block(*instance);
                        instance->stop();
                    }
                }

                co_return astia::error_t::enone;
            }
        };

        uhci_driver driver;
    } // namespace

    int register_driver() {
        astia::hw::driver_handle handle{};

        const astia::i64 result = astia::hw::drivers().register_driver(
            driver, handle, astia::hw::kernel_owner, astia::hw::driver_resource_dma);

        uhci_logs::info("driver registration result=%d", static_cast<int>(result));

        return result == 0 ? 0 : -5;
    }
} // namespace astia::usb::uhci

#else

namespace astia::usb::uhci {
    int register_driver() {
        return 0;
    }
} // namespace astia::usb::uhci

#endif
