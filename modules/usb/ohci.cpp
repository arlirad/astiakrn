#include "ohci.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/usb.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>

#include "hid_keyboard.hpp"
#include "usb_bus.hpp"
#include "usb_protocol.hpp"

#include <new>

// OHCI 1.0 host controller driver for the Allwinner A10.
//
// The A10 exposes two EHCI/OHCI pairs.  The device window is identity-mapped by
// the port's kernel page map, so the controller registers are addressed by
// their physical base directly.  The driver polls the controller: usb.km runs
// at boot from the initrd before interrupt routing exists.
namespace astia::usb::ohci {
    namespace {
        using ohci_logs = astia::log::context<"usb">::child<"ohci">;

        // A10 USB host bases.  OHCI0 (0x01c14400) pairs with EHCI0 and OHCI1
        // (0x01c1c400) with EHCI1; the QEMU cubieboard model uses the same
        // addresses.
        constexpr uint32_t sun4i_ohci0_base = 0x01c14400;
        constexpr uint32_t sun4i_ohci1_base = 0x01c1c400;

        constexpr unsigned timeout_spins = 2000000;

        constexpr unsigned hcca_page       = 0;
        constexpr unsigned ed_page         = 1;
        constexpr unsigned td_page         = 2;
        constexpr unsigned setup_page      = 3;
        constexpr unsigned descriptor_page = 4;
        constexpr unsigned data_page       = 5;
        constexpr unsigned memory_pages    = 6;

        constexpr unsigned ed_stride         = 32;
        constexpr unsigned ed_control_slot   = 0;
        constexpr unsigned ed_bulk_slot      = 1;
        constexpr unsigned ed_interrupt_slot = 2;

        constexpr unsigned td_capacity      = 96;
        constexpr unsigned descriptor_bytes = 4096;
        constexpr unsigned data_bytes       = 4096;
        constexpr unsigned interrupt_slots  = 32;

        constexpr unsigned root_hub_ports = 15;

        inline volatile uint32_t& reg32(volatile uint8_t* base, unsigned offset) {
            return *reinterpret_cast<volatile uint32_t*>(const_cast<uint8_t*>(base) +
                                                         offset);
        }

        void zero_bytes(void* destination, unsigned length) {
            auto* to = static_cast<uint8_t*>(destination);

            for (unsigned i = 0; i < length; ++i) {
                to[i] = 0;
            }
        }

        // ---- DMA cache maintenance ----
        //
        // Cortex-A8 runs with the data cache enabled, so every descriptor or
        // buffer the controller reads must be written back, and everything the
        // controller wrote must be invalidated before the CPU reads it.  QEMU
        // does not model the cache, so these are no-ops there.

        void dma_clean(void* address, unsigned bytes) {
#if defined(__arm__)
            uint32_t ctr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));

            const uint32_t line  = 4u << ((ctr >> 16) & 0xfu);
            const uint32_t begin = reinterpret_cast<uint32_t>(address) & ~(line - 1);
            const uint32_t end   = reinterpret_cast<uint32_t>(address) + bytes;

            for (uint32_t at = begin; at < end; at += line) {
                __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(at) : "memory");
            }

            __asm__ volatile("dsb" ::: "memory");
#else
            (void) address;
            (void) bytes;
#endif
        }

        /// Write back and discard the lines covering a buffer the controller
        /// is about to fill.  Dirty CPU lines must reach memory before they are
        /// dropped, or the later invalidate would discard the device's data.
        void dma_clean_invalidate(void* address, unsigned bytes) {
#if defined(__arm__)
            uint32_t ctr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));

            const uint32_t line  = 4u << ((ctr >> 16) & 0xfu);
            const uint32_t begin = reinterpret_cast<uint32_t>(address) & ~(line - 1);
            const uint32_t end   = reinterpret_cast<uint32_t>(address) + bytes;

            for (uint32_t at = begin; at < end; at += line) {
                __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(at) : "memory");
            }

            __asm__ volatile("dsb" ::: "memory");
#else
            (void) address;
            (void) bytes;
#endif
        }

        /// Discard the lines covering a buffer the controller has written.
        /// Never use this on data the CPU still owns: dirty lines are lost.
        void dma_invalidate(void* address, unsigned bytes) {
#if defined(__arm__)
            uint32_t ctr = 0;

            __asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));

            const uint32_t line  = 4u << ((ctr >> 16) & 0xfu);
            const uint32_t begin = reinterpret_cast<uint32_t>(address) & ~(line - 1);
            const uint32_t end   = reinterpret_cast<uint32_t>(address) + bytes;

            for (uint32_t at = begin; at < end; at += line) {
                __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(at) : "memory");
            }

            __asm__ volatile("dsb" ::: "memory");
#else
            (void) address;
            (void) bytes;
#endif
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
            uint32_t transferred = 0;
        };

        class controller final : public function_host {
            public:
            bool start(uint32_t base, unsigned index) {
                index_ = index;
                base_  = reinterpret_cast<volatile uint8_t*>(static_cast<uint64_t>(base));

                // OHCI descriptors store 32-bit addresses: keep every DMA
                // buffer below 4 GiB.
                if (!memory_.allocate(memory_pages, true, uint64_t{1} << 32)) {
                    ohci_logs::error("DMA memory unavailable");

                    return false;
                }

                zero_bytes(memory_.data(), memory_pages * astia::mm::page_size);

                hcca_ = static_cast<hcca*>(page(hcca_page));

                if (!reset())
                    return false;

                if (!initialize())
                    return false;

                ohci_logs::info("OHCI%u controller ready ports=%u", index_, ports_);

                return true;
            }

            int enumerate_ports() {
                int found = 0;

                for (unsigned port = 1; port <= ports_; ++port) {
                    uint8_t speed = ed_speed_full;

                    if (!reset_port(port, speed))
                        continue;

                    ohci_logs::info("port %u enabled speed=%u", port, speed);

                    port_speed_ = speed;

                    if (enumerate_device(port))
                        ++found;
                }

                return found;
            }

            int host_start_function(int protocol, uint8_t port) override {
                (void) port;

                // The HID class driver is the only class registered and its
                // protocol enum starts at zero.
                if (protocol != 0)
                    return -95;

                const setup_packet boot_protocol{0x21, 0x0b, 0, active_interface_.number,
                                                 0};
                transfer_result    request = control(active_address_, active_max_packet_,
                                                     boot_protocol, nullptr, 0, false);

                if (!request.completed || request.failed) {
                    ohci_logs::info("boot protocol request failed");

                    return -95;
                }

                // A finite idle rate makes the keyboard produce a report even
                // when its state is unchanged, so the interrupt poll below
                // completes instead of NAKing forever on an idle device.
                const setup_packet set_idle{0x21, 0x0a, static_cast<uint16_t>(10 << 8),
                                            active_interface_.number, 0};
                request = control(active_address_, active_max_packet_, set_idle, nullptr,
                                  0, false);

                if (!request.completed || request.failed) {
                    ohci_logs::info("idle rate request failed");

                    return -95;
                }

                uint8_t* report = static_cast<uint8_t*>(page(descriptor_page));

                zero_bytes(report, 8);

                const setup_packet get_report{0xa1, 0x01, static_cast<uint16_t>(0x0100),
                                              active_interface_.number, 8};
                request = control(active_address_, active_max_packet_, get_report, report,
                                  8, true);

                if (!request.completed || request.failed || request.transferred < 8) {
                    ohci_logs::info("input report request failed");

                    return -95;
                }

                hid::boot_report decoded{};

                if (hid::decode_boot_report(report, 8, decoded) !=
                    hid::report_status::accepted) {
                    ohci_logs::info("input report malformed");

                    return -95;
                }

                ohci_logs::info("HID report modifiers=%x keys=%x %x %x %x %x %x",
                                decoded.modifiers, decoded.keys[0], decoded.keys[1],
                                decoded.keys[2], decoded.keys[3], decoded.keys[4],
                                decoded.keys[5]);

                // The interrupt endpoint is the steady-state path: poll one
                // report through the periodic schedule as well.
                const endpoint_model* interrupt =
                    hid::interrupt_in_endpoint(active_interface_);

                if (interrupt == nullptr)
                    return 0;

                uint8_t* interrupt_report = static_cast<uint8_t*>(page(data_page));

                zero_bytes(interrupt_report, 8);

                if (!interrupt_in(active_address_, interrupt->number,
                                  interrupt->max_packet_size, interrupt->interval,
                                  interrupt_report, 8)) {
                    ohci_logs::info("interrupt transfer failed");

                    return 0;
                }

                hid::boot_report interrupt_model{};

                if (hid::decode_boot_report(interrupt_report, 8, interrupt_model) ==
                    hid::report_status::accepted) {
                    ohci_logs::info(
                        "interrupt report modifiers=%x keys=%x %x %x %x %x %x",
                        interrupt_model.modifiers, interrupt_model.keys[0],
                        interrupt_model.keys[1], interrupt_model.keys[2],
                        interrupt_model.keys[3], interrupt_model.keys[4],
                        interrupt_model.keys[5]);
                }

                return 0;
            }

            void host_stop_function(int protocol) override {
                (void) protocol;

                detach_function();
            }

            private:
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

            ed* endpoint_descriptor(unsigned slot) {
                return reinterpret_cast<ed*>(static_cast<uint8_t*>(page(ed_page)) +
                                             slot * ed_stride);
            }

            td* next_td() {
                if (td_index_ >= td_capacity)
                    return nullptr;

                return reinterpret_cast<td*>(static_cast<uint8_t*>(page(td_page)) +
                                             td_index_++ * sizeof(td));
            }

            bool reset() {
                // HCR is self-clearing.  A previous stage may have left it set,
                // so wait for it before requesting a fresh reset.
                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(base_, hc_command_status) & command_hcr) == 0)
                        break;

                    astia::arch::cpu::relax();
                }

                reg32(base_, hc_command_status) = command_hcr;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(base_, hc_command_status) & command_hcr) == 0) {
                        // A reset leaves the controller suspended, with HCCA
                        // cleared.  initialize() programs the frame timing and
                        // the HCCA before moving the functional state to
                        // operational: OHCI 1.0 5.1.1.4 - a running controller
                        // writes its frame number through HCCA+128, which is
                        // physical 0x80 while HCCA is still zero.
                        return true;
                    }

                    astia::arch::cpu::relax();
                }

                ohci_logs::error("controller reset timed out");

                return false;
            }

            bool initialize() {
                rh_descriptor_a_ = reg32(base_, hc_rh_descriptor_a);
                ports_           = rh_descriptor_a_ & rh_a_ndp_mask;

                if (ports_ == 0 || ports_ > root_hub_ports) {
                    ohci_logs::error("unsupported port count %u", ports_);

                    return false;
                }

                power_good_ms_ =
                    ((rh_descriptor_a_ & rh_a_potpgt_mask) >> rh_a_potpgt_shift) * 2;
                if (power_good_ms_ < 100)
                    power_good_ms_ = 100;

                // Power the ports before looking at connect status: an
                // unpowered port reports CCS=0 forever.  A ganged root hub has
                // one global switch (LPSC); a per-port hub is powered in
                // reset_port() when a port is first used.
                if ((rh_descriptor_a_ & rh_a_nps) == 0) {
                    if ((rh_descriptor_a_ & rh_a_psm) == 0)
                        reg32(base_, hc_rh_status) = rh_status_lpsc;

                    delay_ms(power_good_ms_);
                }

                for (unsigned port = 1; port <= ports_; ++port) {
                    const uint32_t status = port_status(port);

                    if ((status & rh_port_write_to_clear) != 0)
                        port_status(port, status & rh_port_write_to_clear);
                }

                return program_schedule();
            }

            /// Program the frame timing, HCCA and list state, then enter the
            /// operational state.  Safe to call again after a controller
            /// reset: it leaves the root hub (and its power-good delay) alone.
            bool program_schedule() {
                // Preserve the frame interval the firmware or reset set up;
                // only fall back to the OHCI defaults when it reads as zero.
                // FIT is toggled on every write of the register (OHCI 1.0
                // 5.1.1.5) so the controller picks up the interval.
                uint32_t interval = reg32(base_, hc_fm_interval);

                if ((interval & fm_interval_fi_mask) == 0)
                    interval = 0x2edfu | (0x2778u << fm_interval_fsmps_shift);

                reg32(base_, hc_fm_interval) = interval ^ fm_interval_fit;
                reg32(base_, hc_periodic_start) =
                    ((interval & fm_interval_fi_mask) * 9) / 10;

                if (reg32(base_, hc_ls_threshold) == 0)
                    reg32(base_, hc_ls_threshold) = 0x628;

                reg32(base_, hc_hcca)            = page_physical(hcca_page);
                reg32(base_, hc_control_head_ed) = 0;
                reg32(base_, hc_bulk_head_ed)    = 0;

                // Interrupts stay disabled: the boot thread polls status.
                reg32(base_, hc_interrupt_disable) = 0xffffffffu;
                reg32(base_, hc_interrupt_status)  = reg32(base_, hc_interrupt_status);

                // Control and bulk lists stay enabled for the life of the
                // driver; the periodic list is enabled around interrupt
                // transfers only.
                uint32_t control = reg32(base_, hc_control);

                control &= ~(control_ple | control_ie);
                control |= control_cle | control_ble;
                reg32(base_, hc_control) = control;

                // Only now is it safe to run: HcHCCA and the frame timing are
                // programmed, so the controller cannot write its frame number
                // through a null HCCA.
                control &= ~control_hcfs_mask;
                control |= control_hcfs_operational;
                reg32(base_, hc_control) = control;

                return true;
            }

            uint32_t port_status(unsigned port) {
                return reg32(base_, hc_rh_port_status + (port - 1) * 4);
            }

            void port_status(unsigned port, uint32_t value) {
                reg32(base_, hc_rh_port_status + (port - 1) * 4) = value;
            }

            bool reset_port(unsigned port, uint8_t& speed) {
                uint32_t status = port_status(port);

                // Power the port before sampling connect status: an unpowered
                // port reports CCS=0 forever.  A ganged hub was powered once
                // in initialize(); a per-port hub is switched here.
                if ((rh_descriptor_a_ & rh_a_nps) == 0 &&
                    (rh_descriptor_a_ & rh_a_psm) != 0 && (status & rh_port_pps) == 0) {
                    port_status(port, rh_port_pps);
                    delay_ms(power_good_ms_);

                    status = port_status(port);
                }

                if ((status & rh_port_ccs) == 0)
                    return false;

                if ((status & rh_port_write_to_clear) != 0)
                    port_status(port, status & rh_port_write_to_clear);

                // Hold the reset for the USB 2.0 10 ms minimum; a controller
                // may keep PRS set longer, so wait for it to clear.
                port_status(port, rh_port_prs);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    status = port_status(port);

                    if ((status & rh_port_prs) == 0)
                        break;

                    astia::arch::cpu::relax();
                }

                delay_ms(10);

                status = port_status(port);

                if ((status & rh_port_pes) == 0) {
                    ohci_logs::warning("port %u did not enable", port);

                    return false;
                }

                speed = (status & rh_port_lsda) != 0 ? ed_speed_low : ed_speed_full;

                // Clear the reset-status change now that the port is enabled.
                port_status(port, status & rh_port_write_to_clear);

                return true;
            }

            // ---- Transfers ----

            enum class schedule {
                control,
                bulk,
                periodic,
            };

            /// Wait until `last` retires or the endpoint halts, then take the
            /// controller off the schedule.  The caller inspects the retired
            /// descriptors' completion codes afterwards.
            transfer_result run(ed& head, td& last, schedule target) {
                transfer_result result{};

                // Completion bits left by an earlier transfer must not be
                // charged to this one.
                reg32(base_, hc_interrupt_status) = interrupt_wd;
                hcca_->done                       = 0;

                dma_clean(&hcca_->done, sizeof hcca_->done);

                switch (target) {
                case schedule::control:
                    arm_control(head);

                    break;
                case schedule::bulk:
                    arm_bulk(head);

                    break;
                case schedule::periodic:
                    arm_periodic(head);

                    break;
                }

                // The timer may not run in every bring-up context: fall back
                // to a spin budget so a NAKing device cannot hang the boot.
                const astia::u32 hz       = astia::arch::timer_hz();
                const astia::u64 deadline = astia::arch::timer_ticks() + hz;

                unsigned spins = 0;

                while (true) {
                    dma_invalidate(&last.control, sizeof last.control);
                    dma_invalidate(&head.head, sizeof head.head);

                    if (td_retired(last.control)) {
                        result.completed = true;

                        break;
                    }

                    if ((head.head & ed_head_halted) != 0) {
                        result.completed = true;
                        result.failed    = true;

                        break;
                    }

                    const bool expired = hz == 0 ? ++spins > timeout_spins
                                                 : astia::arch::timer_ticks() > deadline;
                    if (expired) {
                        ohci_logs::error("transfer timed out");

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                // The controller may still hold the endpoint: skip it, let a
                // frame pass, and unlink it before the descriptors are reused.
                head.control |= ed_skip;

                dma_clean(&head.control, sizeof head.control);
                delay_ms(1);

                bool unlinked = true;

                switch (target) {
                case schedule::control:
                    reg32(base_, hc_control_head_ed) = 0;
                    unlinked = wait_unlinked(hc_control_current_ed, head);

                    break;
                case schedule::bulk:
                    reg32(base_, hc_bulk_head_ed) = 0;
                    unlinked = wait_unlinked(hc_bulk_current_ed, head);

                    break;
                case schedule::periodic:
                    disarm_periodic();

                    unlinked = wait_unlinked(hc_period_current_ed, head);

                    break;
                }

                // Consume whatever the controller published in the done
                // queue before the descriptors go back to the pool.
                (void) take_done_head();

                head.head = 0;
                head.tail = 0;
                head.next = 0;

                dma_clean(&head, sizeof head);

                if (!unlinked) {
                    result.failed = true;

                    recover();
                }

                return result;
            }

            /// Wait until the controller no longer points at `head` from the
            /// given current-ED register.
            bool wait_unlinked(unsigned current_register, const ed& head) {
                const uint32_t self = physical_address(&head) & ed_pointer_mask;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(base_, current_register) & ed_pointer_mask) != self)
                        return true;

                    astia::arch::cpu::relax();
                }

                return false;
            }

            /// Read and acknowledge the done queue.  The descriptors were
            /// inspected by address; clearing the head releases the list.
            uint32_t take_done_head() {
                dma_invalidate(&hcca_->done, sizeof hcca_->done);

                const uint32_t done = hcca_->done;

                hcca_->done = 0;

                dma_clean(&hcca_->done, sizeof hcca_->done);

                reg32(base_, hc_interrupt_status) = interrupt_wd;

                return done;
            }

            /// A stalled endpoint survived the unlink: reset the controller
            /// so no descriptor memory is reused while the controller still
            /// references it.  Recovery re-programs the schedule only - the
            /// root hub stays powered, so there is no power-good delay here.
            void recover() {
                ohci_logs::error("controller reset after a stalled endpoint");

                reg32(base_, hc_command_status) = command_hcr;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(base_, hc_command_status) & command_hcr) == 0)
                        break;

                    astia::arch::cpu::relax();
                }

                if (!program_schedule())
                    ohci_logs::error("controller recovery failed");
            }

            void arm_control(ed& head) {
                reg32(base_, hc_control_head_ed) =
                    physical_address(&head) & ed_pointer_mask;
                reg32(base_, hc_command_status) =
                    reg32(base_, hc_command_status) | command_clf;
            }

            void arm_bulk(ed& head) {
                reg32(base_, hc_bulk_head_ed) = physical_address(&head) & ed_pointer_mask;
                reg32(base_, hc_command_status) =
                    reg32(base_, hc_command_status) | command_blf;
            }

            void arm_periodic(ed& head) {
                const uint32_t entry = physical_address(&head) & ed_pointer_mask;

                for (unsigned slot = 0; slot < interrupt_slots; ++slot) {
                    hcca_->interrupt[slot] = entry;
                }

                dma_clean(hcca_->interrupt, sizeof hcca_->interrupt);

                uint32_t control = reg32(base_, hc_control);

                control |= control_ple;
                reg32(base_, hc_control) = control;
            }

            void disarm_periodic() {
                for (unsigned slot = 0; slot < interrupt_slots; ++slot) {
                    hcca_->interrupt[slot] = 0;
                }

                dma_clean(hcca_->interrupt, sizeof hcca_->interrupt);

                // Disable the periodic list once its table is empty: leaving
                // PLE set would keep the controller walking a dead schedule.
                uint32_t control = reg32(base_, hc_control);

                control &= ~control_ple;
                reg32(base_, hc_control) = control;

                // Let the controller observe the empty table before the ED
                // is recycled.
                delay_ms(1);
            }

            /// Bytes a retired TD moved, using the descriptor's advanced
            /// buffer pointer.
            static uint32_t td_bytes(const td& entry, uint32_t length) {
                return td_transferred(entry.buffer, entry.buffer_end, length);
            }

            transfer_result control(uint8_t address, uint8_t max_packet,
                                    const setup_packet& setup, void* data,
                                    uint16_t length, bool data_in) {
                transfer_result result{};

                uint8_t* setup_buffer = static_cast<uint8_t*>(page(setup_page));

                setup_buffer[0] = setup.request_type;
                setup_buffer[1] = setup.request;
                setup_buffer[2] = static_cast<uint8_t>(setup.value & 0xffu);
                setup_buffer[3] = static_cast<uint8_t>(setup.value >> 8);
                setup_buffer[4] = static_cast<uint8_t>(setup.index & 0xffu);
                setup_buffer[5] = static_cast<uint8_t>(setup.index >> 8);
                setup_buffer[6] = static_cast<uint8_t>(setup.length & 0xffu);
                setup_buffer[7] = static_cast<uint8_t>(setup.length >> 8);

                td_index_ = 0;

                td* setup_td = next_td();
                td* data_td  = nullptr;
                td* status_td;

                if (setup_td == nullptr)
                    return result;

                if (length != 0) {
                    data_td = next_td();
                    if (data_td == nullptr)
                        return result;
                }

                status_td = next_td();
                if (status_td == nullptr)
                    return result;

                const uint32_t setup_physical = page_physical(setup_page);
                const uint32_t data_physical =
                    data != nullptr ? physical_address(data) : page_physical(data_page);

                // Setup stage: 8 bytes OUT with DATA0, no completion interrupt.
                fill_td(*setup_td,
                        data_td != nullptr ? physical_address(data_td)
                                           : physical_address(status_td),
                        make_td_control(td_dp_setup, td_t_data0), setup_physical,
                        setup_physical + 7);

                uint32_t data_end = 0;

                if (data_td != nullptr) {
                    data_end = length != 0 ? data_physical + length - 1 : 0;

                    fill_td(*data_td, physical_address(status_td),
                            make_td_control(data_in ? td_dp_in : td_dp_out, td_t_data1, 3,
                                            0, data_in),
                            data_physical, data_end);
                }

                // Status stage: zero length, opposite direction, DATA1.  With
                // no data stage the device is sent the zero-length IN; after
                // an IN data stage the host sends the zero-length OUT.
                const uint32_t status_pid =
                    data_td != nullptr && data_in ? td_dp_out : td_dp_in;

                fill_td(*status_td, 0, make_td_control(status_pid, td_t_data1), 0, 0);

                ed* head = endpoint_descriptor(ed_control_slot);

                head->control = make_ed_control(
                    address, 0, ed_direction_td,
                    port_speed_ == ed_speed_low ? ed_speed_low : ed_speed_full,
                    max_packet);
                head->tail = 0;
                head->head = physical_address(setup_td);
                head->next = 0;

                dma_clean(setup_buffer, 8);

                if (data_td != nullptr && data != nullptr) {
                    // IN buffers are zeroed by the CPU, so their dirty lines
                    // must be written back before they are invalidated; OUT
                    // buffers only need the write-back.
                    if (data_in)
                        dma_clean_invalidate(data, length);

                    else
                        dma_clean(data, length);
                }

                dma_clean(page(td_page), td_index_ * sizeof(td));
                dma_clean(head, sizeof(ed));

                result = run(*head, *status_td, schedule::control);

                dma_invalidate(setup_td, sizeof(td));

                if (data_td != nullptr) {
                    dma_invalidate(data_td, sizeof(td));

                    if (data_in && data != nullptr)
                        dma_invalidate(data, length);
                }

                dma_invalidate(status_td, sizeof(td));

                if (!result.completed)
                    return result;

                result.failed = result.failed || td_failed(setup_td->control) ||
                                td_failed(status_td->control);

                if (data_td != nullptr) {
                    result.failed      = result.failed || td_failed(data_td->control);
                    result.transferred = td_bytes(*data_td, length);
                }

                if (result.failed)
                    ohci_logs::error("control transfer failed setup=%x data=%x status=%x",
                                     setup_td->control,
                                     data_td != nullptr ? data_td->control : 0,
                                     status_td->control);

                return result;
            }

            /// One bulk transfer.  `toggle` is the endpoint's data toggle: the
            /// driver owns it between transfers and carries it in the ED.
            transfer_result bulk(uint8_t address, uint8_t endpoint, uint16_t max_packet,
                                 void* data, uint16_t length, bool data_in,
                                 bool& toggle) {
                transfer_result result{};

                td_index_ = 0;

                td* entry = next_td();

                if (entry == nullptr)
                    return result;

                const uint32_t buffer = physical_address(data);

                fill_td(*entry, 0,
                        make_td_control(data_in ? td_dp_in : td_dp_out, td_t_toggle, 3, 0,
                                        data_in),
                        buffer, length != 0 ? buffer + length - 1 : 0);

                ed* head = endpoint_descriptor(ed_bulk_slot);

                head->control = make_ed_control(
                    address, endpoint, data_in ? ed_direction_in : ed_direction_out,
                    port_speed_ == ed_speed_low ? ed_speed_low : ed_speed_full,
                    max_packet);
                head->tail = 0;
                head->head = physical_address(entry) | (toggle ? ed_head_toggle : 0);
                head->next = 0;

                if (data_in)
                    dma_clean_invalidate(data, length);

                else
                    dma_clean(data, length);

                dma_clean(entry, sizeof(td));
                dma_clean(head, sizeof(ed));

                result = run(*head, *entry, schedule::bulk);

                dma_invalidate(entry, sizeof(td));

                if (data_in)
                    dma_invalidate(data, length);

                if (result.completed) {
                    result.failed      = result.failed || td_failed(entry->control);
                    result.transferred = td_bytes(*entry, length);

                    if (!result.failed)
                        toggle =
                            advance_data_toggle(toggle, result.transferred, max_packet);
                }

                return result;
            }

            /// One interrupt IN transfer through the periodic schedule.  The
            /// transfer is a one-shot poll, so the ED is linked from every
            /// interrupt-table slot instead of honouring `interval`.
            bool interrupt_in(uint8_t address, uint8_t endpoint, uint16_t max_packet,
                              uint8_t interval, void* data, uint16_t length) {
                (void) interval;

                td_index_ = 0;

                td* entry = next_td();

                if (entry == nullptr)
                    return false;

                const uint32_t buffer = physical_address(data);

                fill_td(*entry, 0, make_td_control(td_dp_in, td_t_toggle, 3, 0, true),
                        buffer, length != 0 ? buffer + length - 1 : 0);

                ed* head = endpoint_descriptor(ed_interrupt_slot);

                head->control = make_ed_control(
                    address, endpoint, ed_direction_in,
                    port_speed_ == ed_speed_low ? ed_speed_low : ed_speed_full,
                    max_packet);
                head->tail = 0;
                head->head =
                    physical_address(entry) | (interrupt_toggle_ ? ed_head_toggle : 0);
                head->next = 0;

                dma_clean_invalidate(data, length);
                dma_clean(entry, sizeof(td));
                dma_clean(head, sizeof(ed));

                transfer_result result = run(*head, *entry, schedule::periodic);

                dma_invalidate(entry, sizeof(td));
                dma_invalidate(data, length);

                if (!result.completed || result.failed || td_failed(entry->control))
                    return false;

                interrupt_toggle_ = advance_data_toggle(
                    interrupt_toggle_, td_bytes(*entry, length), max_packet);

                return true;
            }

            /// Bulk-only transport INQUIRY against a mass-storage interface:
            /// command block out, inquiry data in, status block in.  This is
            /// the smallest real bulk round trip and proves the data path.
            bool bot_inquiry(uint8_t address, const endpoint_model& bulk_in,
                             const endpoint_model& bulk_out) {
                uint8_t* buffer = static_cast<uint8_t*>(page(data_page));

                zero_bytes(buffer, data_bytes);

                buffer[0]  = 'U';
                buffer[1]  = 'S';
                buffer[2]  = 'B';
                buffer[3]  = 'C';
                buffer[4]  = 0x78;
                buffer[5]  = 0x56;
                buffer[6]  = 0x34;
                buffer[7]  = 0x12;
                buffer[8]  = 36; // expected data length
                buffer[9]  = 0;
                buffer[10] = 0;
                buffer[11] = 0;
                buffer[12] = 0x80; // device-to-host
                buffer[13] = 0;    // LUN
                buffer[14] = 6;    // command length
                buffer[15] = 0x12; // INQUIRY
                buffer[19] = 36;

                bool toggle_out = false;
                bool toggle_in  = false;

                transfer_result step =
                    bulk(address, bulk_out.number, bulk_out.max_packet_size, buffer, 31,
                         false, toggle_out);

                if (!step.completed || step.failed || step.transferred != 31) {
                    ohci_logs::error("bulk CBW failed");

                    return false;
                }

                zero_bytes(buffer, data_bytes);

                // The BOT data stage starts at DATA1, following the CBW's
                // DATA0 (USB Mass Storage Class Bulk-Only Transport 1.0 §5.3).
                // QEMU does not model toggles, so this is a spec requirement
                // the host test cannot observe.
                toggle_in = true;

                step = bulk(address, bulk_in.number, bulk_in.max_packet_size, buffer, 36,
                            true, toggle_in);

                if (!step.completed || step.failed || step.transferred != 36) {
                    ohci_logs::error("bulk inquiry data failed");

                    return false;
                }

                const uint32_t vendor = static_cast<uint32_t>(buffer[8]) |
                                        (static_cast<uint32_t>(buffer[9]) << 8) |
                                        (static_cast<uint32_t>(buffer[10]) << 16) |
                                        (static_cast<uint32_t>(buffer[11]) << 24);
                const uint32_t product = static_cast<uint32_t>(buffer[16]) |
                                         (static_cast<uint32_t>(buffer[17]) << 8) |
                                         (static_cast<uint32_t>(buffer[18]) << 16) |
                                         (static_cast<uint32_t>(buffer[19]) << 24);

                // The CSW buffer is a DMA target: it must be controller-visible
                // memory, never a stack address truncated into a TD pointer.
                uint8_t* status = static_cast<uint8_t*>(page(descriptor_page));

                zero_bytes(status, 13);

                // The CSW is always DATA1, independent of where the data stage
                // left the toggle: a data stage that is a multiple of the
                // endpoint packet size advances DATA1 back to DATA0, but the
                // BOT status stage still starts at DATA1.
                bool toggle_status = true;

                step = bulk(address, bulk_in.number, bulk_in.max_packet_size, status, 13,
                            true, toggle_status);

                if (!step.completed || step.failed || step.transferred != 13) {
                    ohci_logs::error("bulk CSW failed");

                    return false;
                }

                const uint32_t signature = static_cast<uint32_t>(status[0]) |
                                           (static_cast<uint32_t>(status[1]) << 8) |
                                           (static_cast<uint32_t>(status[2]) << 16) |
                                           (static_cast<uint32_t>(status[3]) << 24);

                if (signature != 0x53425355u || status[12] != 0) {
                    ohci_logs::error("bulk status signature=%x status=%u", signature,
                                     status[12]);

                    return false;
                }

                ohci_logs::info("bulk inquiry vendor=%x product=%x", vendor, product);

                return true;
            }

            bool enumerate_device(unsigned port) {
                const usb_speed protocol_speed =
                    port_speed_ == ed_speed_low ? usb_speed::low : usb_speed::full;
                uint8_t* descriptor = static_cast<uint8_t*>(page(descriptor_page));

                zero_bytes(descriptor, descriptor_bytes);

                uint8_t max_packet = 8;

                transfer_result result = control(
                    0, max_packet, get_descriptor_request(descriptor_device, 0, 8),
                    descriptor, 8, true);

                if (!result.completed || result.failed || result.transferred < 8) {
                    ohci_logs::error("device descriptor (8) failed");

                    return false;
                }

                max_packet = descriptor[7];

                if (!valid_packet_size0(max_packet, protocol_speed)) {
                    ohci_logs::error("invalid ep0 packet size %u", max_packet);

                    return false;
                }

                const uint8_t address = next_address_++;

                result = control(0, max_packet, set_address_request(address), nullptr, 0,
                                 false);

                if (!result.completed || result.failed) {
                    ohci_logs::error("set address failed");

                    return false;
                }

                delay_ms(2);

                zero_bytes(descriptor, descriptor_bytes);

                result = control(address, max_packet,
                                 get_descriptor_request(descriptor_device, 0, 18),
                                 descriptor, 18, true);

                device_descriptor device{};

                if (!result.completed || result.failed ||
                    !parse_device_descriptor(descriptor, 18, device, protocol_speed)) {
                    ohci_logs::error("device descriptor parse failed");

                    return false;
                }

                ohci_logs::info("device vid=%x pid=%x class=%u", device.vendor_id,
                                device.product_id, device.device_class);

                zero_bytes(descriptor, descriptor_bytes);

                result = control(address, max_packet, get_configuration_request(),
                                 descriptor, 9, true);

                if (!result.completed || result.failed || result.transferred < 9) {
                    ohci_logs::error("configuration header failed");

                    return false;
                }

                const uint16_t total = le16(descriptor + 2);

                if (total < 9 || total > descriptor_bytes) {
                    ohci_logs::error("configuration length %u unsupported", total);

                    return false;
                }

                zero_bytes(descriptor, descriptor_bytes);

                result =
                    control(address, max_packet,
                            get_descriptor_request(descriptor_configuration, 0, total),
                            descriptor, total, true);

                // The parsed model is large; the boot thread's kernel stack is
                // 64 KiB, so keep it in module BSS instead of a stack frame.
                static configuration_model configuration{};

                if (!result.completed || result.failed ||
                    !parse_configuration_descriptor(descriptor, total, configuration)) {
                    ohci_logs::error("configuration parse failed");

                    return false;
                }

                result = control(address, max_packet,
                                 set_configuration_request(configuration.value), nullptr,
                                 0, false);

                if (!result.completed || result.failed) {
                    ohci_logs::error("set configuration failed");

                    return false;
                }

                ohci_logs::info("device configured interfaces=%u",
                                configuration.interface_descriptors);

                active_address_    = address;
                active_max_packet_ = max_packet;

                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (!hid::is_boot_keyboard(item))
                        continue;

                    active_interface_ = item;

                    if (!publish_hid_function(port, item)) {
                        ohci_logs::error("HID function publish failed");

                        return false;
                    }

                    if (!bind_function()) {
                        ohci_logs::error("HID class bind failed");

                        return false;
                    }

                    ohci_logs::info("HID class bound interface=%u", item.number);

                    return true;
                }

                // Mass storage has no Astia class driver: exercise one
                // bulk-only INQUIRY so the bulk data path is covered too.
                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (item.interface_class != 8) // mass storage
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

                    if (bot_inquiry(address, *bulk_in, *bulk_out))
                        ohci_logs::info("mass-storage bulk path ok");

                    return true;
                }

                ohci_logs::info("no class driver for the attached device");

                return true;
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

                const char* device_name   = index_ == 0 ? "usb:ohci0" : "usb:ohci1";
                const char* function_name = index_ == 0 ? "usb:ohci0:f0" : "usb:ohci1:f0";

                usb_node_ = astia::hw::make_usb_device(device_name, next_usb_identity_++);

                if (!usb_node_ || !usb_bus().add_child(usb_node_)) {
                    usb_node_ = {};

                    return false;
                }

                function_node_ =
                    astia::hw::make_usb_function(function_name, usb_node_->identity(),
                                                 astia::hw::usb_function_kind::hid);
                if (!function_node_) {
                    detach_function();

                    return false;
                }

                // Store the function_host subobject, not the most-derived
                // controller: class drivers cast the opaque context straight
                // to function_host* and a secondary base needs the adjustment.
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
                // (-ESRCH).  The class driver's start path is synchronous, so
                // drive the binding coroutine here directly.
                auto operation = astia::hw::drivers().bind_device(
                    static_cast<astia::mm::shptr<astia::hw::device_info>&&>(candidate),
                    active_function_);

                unsigned spins = 0;

                while (!operation.done() && operation.resume() && ++spins < 1000000) {
                }

                if (!operation.done()) {
                    ohci_logs::error("bind did not finish");

                    return false;
                }

                const astia::i64* bound = operation.value();

                if (bound == nullptr || *bound != 0) {
                    ohci_logs::error("bind result=%d",
                                     bound != nullptr ? static_cast<int>(*bound) : -1);

                    return false;
                }

                return true;
            }

            volatile uint8_t*                         base_ = nullptr;
            astia::mm::dma_buffer                     memory_{};
            hcca*                                     hcca_ = nullptr;
            astia::mm::shptr<astia::hw::usb_device>   usb_node_{};
            astia::mm::shptr<astia::hw::usb_function> function_node_{};
            astia::hw::device_handle                  active_function_{};
            interface_model                           active_interface_{};
            uint32_t                                  rh_descriptor_a_   = 0;
            unsigned                                  ports_             = 0;
            unsigned                                  power_good_ms_     = 100;
            unsigned                                  index_             = 0;
            unsigned                                  td_index_          = 0;
            uint8_t                                   next_address_      = 1;
            uint8_t                                   port_speed_        = ed_speed_full;
            uint8_t                                   active_address_    = 0;
            uint8_t                                   active_max_packet_ = 64;
            astia::u32                                next_usb_identity_ = 0;
            bool                                      interrupt_toggle_  = false;
        };

        controller controller_instance;
    } // namespace

    int probe_sun4i() {
        // The class binding stores a function_host pointer in the USB topology,
        // which outlives this call: the controllers must live in module BSS,
        // not on the stack of the probe.
        //
        // Lifetime rule: module_main() marks the image resident, so this
        // storage cannot be unloaded while a binding exists.  Any future
        // unload path must detach the function first - host_stop_function()
        // runs detach_function() - before the image is released.
        alignas(controller) static unsigned char storage[2][sizeof(controller)];
        static controller*                       instances[2] = {nullptr, nullptr};

        // EHCI hands a full/low-speed port to its companion with
        // PORTSC.POWNER, so both OHCI controllers are driven: OHCI0 receives
        // the first pair's handed-off devices and OHCI1 the second pair's.
        constexpr uint32_t bases[] = {sun4i_ohci0_base, sun4i_ohci1_base};

        int found = 0;

        for (unsigned index = 0; index < 2; ++index) {
            if (instances[index] == nullptr)
                instances[index] = new (storage[index]) controller;

            if (!instances[index]->start(bases[index], index)) {
                ohci_logs::error("OHCI%u unavailable", index);

                continue;
            }

            const int devices = instances[index]->enumerate_ports();

            ohci_logs::info("OHCI%u enumeration finished devices=%d", index, devices);

            if (devices > 0)
                found += devices;
        }

        return found;
    }
} // namespace astia::usb::ohci
