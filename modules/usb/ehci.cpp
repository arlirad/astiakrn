#include "ehci.hpp"

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/platform.hpp>
#include <astia/hw/usb.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>

#include "hid_keyboard.hpp"
#include "usb_bus.hpp"
#include "usb_protocol.hpp"

#if defined(ASTIA_USB_EHCI_SUN4I)
#include "board.hpp"
#endif

#include <new>

// EHCI host controller driver for the Allwinner A10 bring-up.
//
// The A10 exposes two EHCI/OHCI pairs.  The device window is identity-mapped
// by the port's kernel page map, so the controller registers are addressed by
// their physical base directly.  Transfers use the asynchronous schedule only
// (control and bulk); the periodic schedule is added with the class paths.
namespace astia::usb::ehci {
    namespace {
        using ehci_logs = astia::log::context<"usb">::child<"ehci">;

        // The A10 exposes two EHCI/OHCI pairs.  Their MMIO bases come from
        // the platform bus (device tree on hardware, the board table in the
        // port when firmware hands over no FDT); nothing here is hardcoded.
        constexpr unsigned controller_slots = 4;

        constexpr unsigned timeout_spins = 2000000;

        // Smallest reg range worth touching: the EHCI capability and
        // operational registers live in the first 0x100 bytes.
        constexpr astia::u64 ehci_min_window = 0x100;

        constexpr unsigned qh_page         = 0;
        constexpr unsigned qtd_page        = 1;
        constexpr unsigned setup_page      = 2;
        constexpr unsigned descriptor_page = 3;
        constexpr unsigned data_page       = 4;
        constexpr unsigned frame_page      = 5;
        constexpr unsigned data_bytes      = 4096;
        constexpr unsigned memory_pages    = 6;

        constexpr unsigned qtd_capacity = 64;

        constexpr unsigned qh_control_slot    = 0;
        constexpr unsigned qh_bulk_slot       = 1;
        constexpr unsigned qh_list_slot       = 3;
        constexpr unsigned qh_interrupt_slot  = 2;
        constexpr unsigned qh_spare_slot      = 4;
        constexpr unsigned qh_stride          = 128; // qh is 96 bytes with padding
        constexpr unsigned descriptor_bytes   = 4096;
        constexpr unsigned frame_list_entries = 1024;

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
        // buffer the controller reads must be written back, and everything
        // the controller wrote must be invalidated before the CPU reads it.
        // QEMU does not model the cache, so these are no-ops there.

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
        /// is about to fill.  The CPU may have touched the buffer (zeroing it,
        /// for example), so its dirty lines must reach memory before they are
        /// dropped - otherwise the later invalidate would discard them and the
        /// device's data with them.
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

        class controller final : public function_host,
                                 public astia::hw::usb_function_host {
            struct endpoint_toggle {
                uint8_t address = 0;
                bool    toggle  = false;
                bool    used    = false;
            };

            public:
            bool start(uintptr_t base) {
                base_ = reinterpret_cast<volatile uint8_t*>(base);

                // The A10 has no IOMMU and the descriptors store 32-bit
                // addresses: keep every DMA buffer below 4 GiB.  Descriptor
                // placement has only been validated with buffers in the lower
                // half of DRAM on the A10 (a Host System Error was observed
                // with them at the very top), so cap at 1.25 GiB - a
                // conservative placement that any 32-bit EHCI accepts.
                constexpr astia::u64 dma_physical_limit = 0x50000000;

                if (!memory_.allocate(memory_pages, true, dma_physical_limit)) {
                    ehci_logs::error("DMA memory unavailable");

                    return false;
                }

                zero_bytes(memory_.data(), memory_pages * astia::mm::page_size);

                // CAPLENGTH is a byte register; the operational block starts
                // that many bytes after the capability registers.
                op_ = base_ + base_[cap_caplength];

                const uint32_t hcsparams = reg32(base_, cap_hcsparams);
                const uint32_t hccparams = reg32(base_, cap_hccparams);

                ports_ = static_cast<unsigned>((hcsparams >> hcs_nports_shift) &
                                               hcs_nports_mask);
                port_power_control_ = (hcsparams & hcs_ppc) != 0;

                if (hccparams & hcc_address_64bit)
                    ehci_logs::info("64-bit descriptors: high pointers stay zero");

                if (!reset())
                    return false;

                if (!initialize_schedule())
                    return false;

                ehci_logs::info("controller ready ports=%u ppc=%u", ports_,
                                port_power_control_ ? 1u : 0u);

                return true;
            }

            int enumerate_ports() {
                int found = 0;

                for (unsigned port = 1; port <= ports_; ++port) {
                    (void) power_port(port);

                    volatile uint32_t& portsc = reg32(op_, op_portsc + (port - 1) * 4);

                    port_ownership ownership{};

                    ownership.observe((portsc & port_connected) != 0,
                                      (portsc & port_owner) != 0);

                    // A companion-owned port (or an empty one) is not ours.
                    if (ownership.step() != port_action::reset)
                        continue;

                    uint8_t speed = 0;

                    if (reset_port(port, speed)) {
                        ehci_logs::info("port %u enabled speed=%u", port, speed);

                        speed_ = speed;

                        if (enumerate_device(port, speed))
                            ++found;

                        continue;
                    }

                    // The reset did not enable the port: a full/low-speed
                    // device must be handed to its companion.
                    ownership.observe((portsc & port_connected) != 0,
                                      (portsc & port_owner) != 0);
                    ownership.reset_finished((portsc & port_enabled) != 0);

                    if (ownership.step() != port_action::hand_off)
                        continue;

                    portsc = (portsc & ~port_change_bits) | port_owner;

                    ownership.handoff_finished((portsc & port_owner) != 0);

                    if (ownership.companion)
                        ehci_logs::info("port %u handed to companion", port);
                    else
                        ehci_logs::warning("port %u has no companion", port);
                }

                return found;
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

            qh* queue_head(unsigned slot) {
                return reinterpret_cast<qh*>(static_cast<uint8_t*>(page(qh_page)) +
                                             slot * qh_stride);
            }

            qtd* next_qtd() {
                if (qtd_index_ >= qtd_capacity)
                    return nullptr;

                return reinterpret_cast<qtd*>(static_cast<uint8_t*>(page(qtd_page)) +
                                              qtd_index_++ * sizeof(qtd));
            }

            bool reset() {
                // HCRESET is only defined while the controller is halted.  It
                // may already be halted (cold boot) or still running from
                // firmware, in which case ask it to stop first.
                bool halted = false;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if (reg32(op_, op_usbsts) & sts_halted) {
                        halted = true;

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                if (!halted) {
                    reg32(op_, op_usbcmd) =
                        reg32(op_, op_usbcmd) &
                        ~(cmd_run | cmd_periodic_enable | cmd_async_enable);

                    for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                        if (reg32(op_, op_usbsts) & sts_halted) {
                            halted = true;

                            break;
                        }

                        astia::arch::cpu::relax();
                    }
                }

                if (!halted) {
                    ehci_logs::error("controller did not halt");

                    return false;
                }

                reg32(op_, op_usbcmd) = cmd_hcreset;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(op_, op_usbcmd) & cmd_hcreset) == 0)
                        return true;

                    astia::arch::cpu::relax();
                }

                ehci_logs::error("controller reset timed out");

                return false;
            }

            bool initialize_schedule() {
                qh* control   = queue_head(qh_control_slot);
                qh* bulk      = queue_head(qh_bulk_slot);
                qh* list_head = queue_head(qh_list_slot);

                // Horizontal links are typed: bits 1:0 = 01 selects a queue
                // head (a bare address reads as an isochronous descriptor).
                // The H bit belongs to the dedicated reclaim-list head only;
                // a transfer QH marked as head is outside the spec.
                control->horizontal   = physical_address(bulk) | link_type_qh;
                bulk->horizontal      = physical_address(list_head) | link_type_qh;
                list_head->horizontal = physical_address(control) | link_type_qh;

                configure_qh(*list_head, 0, 0, 64, speed_high, false, true);
                idle_qh(*list_head);
                configure_qh(*control, 0, 0, 64, speed_high, true, false);
                idle_qh(*control);
                configure_qh(*bulk, 0, 0, 64, speed_high, false, false);
                idle_qh(*bulk);

                // The controller starts walking as soon as the run bit is
                // set: every queue head must already be in memory.
                dma_clean(page(qh_page), astia::mm::page_size);

                // Even with the periodic schedule disabled, give the
                // controller a valid frame list: the A10 EHCI raises a Host
                // System Error on the first async fetch if it prefetches a
                // null periodic base.  Every entry points at one inactive QH.
                qh* const spare = queue_head(qh_spare_slot);

                configure_qh(*spare, 0, 0, 64, speed_high, false, false);
                idle_qh(*spare);

                spare->horizontal = physical_address(spare) | link_type_qh;

                auto* const frame_list = reinterpret_cast<uint32_t*>(page(frame_page));

                for (unsigned index = 0; index < 1024; ++index) {
                    frame_list[index] = physical_address(spare) | link_type_qh;
                }

                dma_clean(page(frame_page), astia::mm::page_size);
                dma_clean(spare, sizeof(qh));

                reg32(op_, op_ctrldssegment)    = 0;
                reg32(op_, op_asynclistaddr)    = physical_address(list_head);
                reg32(op_, op_periodiclistbase) = physical_address(frame_list);

                // Eight microframes of interrupt threshold; interrupts stay
                // disabled because the bring-up polls the status register.
                reg32(op_, op_configflag) = 1;
                reg32(op_, op_usbcmd) =
                    cmd_run | cmd_async_enable | (8u << cmd_itc_shift);

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(op_, op_usbsts) & sts_halted) == 0)
                        return true;

                    astia::arch::cpu::relax();
                }

                ehci_logs::error("controller did not start cmd=%x sts=%x "
                                 "qh-next=%x qh-token=%x",
                                 reg32(op_, op_usbcmd), reg32(op_, op_usbsts),
                                 control->horizontal, control->token);

                return false;
            }

            bool power_port(unsigned port) {
                volatile uint32_t& portsc = reg32(op_, op_portsc + (port - 1) * 4);

                uint32_t value = portsc;

                if ((value & port_owner) != 0)
                    return false;

                if ((value & port_power) == 0)
                    portsc = value | port_power;

                delay_ms(20);

                return (portsc & port_power) != 0 || !port_power_control_;
            }

            bool reset_port(unsigned port, uint8_t& speed) {
                volatile uint32_t& portsc = reg32(op_, op_portsc + (port - 1) * 4);

                uint32_t value = portsc;

                if ((value & port_connected) == 0 || (value & port_owner) != 0)
                    return false;

                // A previous session may have left the port enabled; PED is
                // write-one-to-clear from the guest side, so drop it before
                // starting a new reset.
                portsc = (value & ~port_change_bits) & ~port_enabled;

                value  = portsc;
                portsc = (value & ~port_change_bits) | port_reset;

                // EHCI requires the reset to be held for 50 ms.  QEMU clears
                // the bit itself once the virtual clock has advanced.
                delay_ms(50);

                value = portsc;

                if ((value & port_reset) != 0)
                    portsc = (value & ~port_change_bits) & ~port_reset;

                // USB 2.0 7.1.7.5: the port needs a 10 ms recovery interval
                // after the reset is released before it is used again.
                delay_ms(10);

                bool enabled = false;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    value = portsc;

                    // A full/low-speed device is handed to the OHCI companion
                    // (owner set) or may have been unplugged: neither can be
                    // driven by this controller.
                    if ((value & port_owner) != 0 || (value & port_connected) == 0)
                        return false;

                    if ((value & port_enabled) != 0) {
                        enabled = true;

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                if (!enabled)
                    return false;

                // An EHCI-owned port is high speed by definition: the PORTSC
                // speed field is only meaningful for a companion port, and on
                // the A10 it reads 0 for this high-speed WiFi module.  Trusting
                // it programmed a full-speed QH and the descriptor read failed.
                const uint8_t reported =
                    static_cast<uint8_t>((value >> port_speed_shift) & port_speed_mask);
                if (reported != speed_high)
                    ehci_logs::info("port %u speed bits=%u, treating as high speed", port,
                                    reported);

                speed = speed_high;

                portsc = value | port_change_bits;

                return true;
            }

            /// Drop a queue head whose transfer timed out: terminate the
            /// overlay chain, ring the asynchronous-advance doorbell, wait for
            /// the controller to acknowledge, then reclaim the head.
            void unlink_async(qh& head) {
                head.next_qtd = link_terminate;

                dma_clean(&head, sizeof head);

                reg32(op_, op_usbcmd) = reg32(op_, op_usbcmd) | cmd_async_advance;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(op_, op_usbsts) & sts_async_advance) != 0) {
                        // The advance interrupt bit is write-one-to-clear.
                        reg32(op_, op_usbsts) = sts_async_advance;

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                idle_qh(head);
                dma_clean(&head, sizeof head);
            }

            transfer_result transfer(qh& head, qtd* first, qtd* last) {
                transfer_result result{};

                // Completion bits left by an earlier transfer must not be
                // charged to this one.
                reg32(op_, op_usbsts) =
                    reg32(op_, op_usbsts) &
                    (sts_usb_interrupt | sts_error_bits | sts_async_advance);

                idle_qh(head);

                // The controller must never see a queue head that points at
                // descriptors the CPU has not written back: clean the chain,
                // arm the head, then clean the head.
                dma_clean(page(qtd_page), qtd_index_ * sizeof(qtd));

                submit_qh(head, physical_address(first));
                dma_clean(&head, sizeof head);

                const astia::u32 hz       = astia::arch::timer_hz();
                const astia::u64 deadline = astia::arch::timer_ticks() + hz; // 1 s

                while (true) {
                    dma_invalidate(last, sizeof(qtd));

                    if (!token_active(last->token))
                        break;

                    // A halted queue head stops the chain: the trailing qTD
                    // stays active, so the overlay status is the only place
                    // the error surfaces.
                    dma_invalidate(&head, sizeof head);

                    if ((head.token & qtd_halted) != 0) {
                        result.completed = true;
                        result.failed    = true;

                        reg32(op_, op_usbsts) = sts_usb_interrupt | sts_error_bits;

                        return result;
                    }

                    if (astia::arch::timer_ticks() > deadline) {
                        unlink_async(head);

                        return result;
                    }

                    astia::arch::cpu::relax();
                }

                result.completed = true;
                result.failed    = token_failed(last->token);

                const uint32_t status = reg32(op_, op_usbsts);

                if ((status & sts_error_bits) != 0) {
                    result.failed = true;

                    // USBSTS error bits are write-one-to-clear.
                    reg32(op_, op_usbsts) = status & sts_error_bits;
                }

                reg32(op_, op_usbsts) = sts_usb_interrupt;

                return result;
            }

            /// Serialises every user of the shared transfer machinery (qTD
            /// pool, queue-head slots, setup/data staging pages) - class
            /// drivers, the mass-storage probe and the public function host
            /// all funnel through here.  Callers that already hold the lock
            /// use the `_locked` variants.
            transfer_result control(uint8_t address, uint8_t max_packet,
                                    const setup_packet& setup, void* data,
                                    uint16_t length, bool data_in) {
                astia::core::spinlock_guard guard(transfer_lock_);

                return control_locked(address, max_packet, setup, data, length, data_in);
            }

            transfer_result control_locked(uint8_t address, uint8_t max_packet,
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

                qtd_index_ = 0;

                qtd* setup_qtd = next_qtd();

                if (setup_qtd == nullptr)
                    return result;

                qtd* data_qtd = nullptr;
                qtd* status_qtd;

                if (length != 0) {
                    data_qtd = next_qtd();
                    if (data_qtd == nullptr)
                        return result;
                }

                status_qtd = next_qtd();
                if (status_qtd == nullptr)
                    return result;

                const uint32_t setup_physical = page_physical(setup_page);
                const uint32_t data_physical =
                    data != nullptr ? physical_address(data) : page_physical(data_page);

                // Setup stage: 8 bytes out, DATA0, no completion interrupt.
                fill_qtd(*setup_qtd,
                         data_qtd != nullptr ? physical_address(data_qtd)
                                             : physical_address(status_qtd),
                         link_terminate, make_token(pid_setup, 8, false, false),
                         setup_physical);

                if (data_qtd != nullptr)
                    fill_qtd(*data_qtd, physical_address(status_qtd), link_terminate,
                             make_token(data_in ? pid_in : pid_out, length, true, false),
                             data_physical);

                // Status stage: zero length, opposite direction, DATA1.  With
                // no data stage the device sends the zero-length IN; after an
                // IN data stage the host sends the zero-length OUT.
                const uint8_t status_pid =
                    data_qtd != nullptr && data_in ? pid_out : pid_in;

                fill_qtd(*status_qtd, link_terminate, link_terminate,
                         make_token(status_pid, 0, true, true), 0);

                qh* head = queue_head(qh_control_slot);

                configure_qh(*head, address, 0, max_packet, speed_, true, false);

                dma_clean(setup_buffer, 8);

                if (data_qtd != nullptr && data != nullptr) {
                    // IN buffers are zeroed by the CPU, so their dirty lines
                    // must be written back before they are invalidated; OUT
                    // buffers only need the write-back.
                    if (data_in)
                        dma_clean_invalidate(data, length);
                    else
                        dma_clean(data, length);
                }

                result = transfer(*head, setup_qtd, status_qtd);

                if (!result.completed || result.failed) {
                    // The controller owns these structures: pull its writes
                    // back before reporting what it actually did.
                    dma_invalidate(head, sizeof(qh));
                    dma_invalidate(setup_qtd, sizeof(qtd));
                    dma_invalidate(status_qtd, sizeof(qtd));

                    if (data_qtd != nullptr)
                        dma_invalidate(data_qtd, sizeof(qtd));

                    ehci_logs::error("qh token=%x cur=%x next=%x alt=%x", head->token,
                                     head->current_qtd, head->next_qtd,
                                     head->alt_next_qtd);
                    ehci_logs::error("setup=%x data=%x status=%x usbsts=%x",
                                     setup_qtd->token,
                                     data_qtd != nullptr ? data_qtd->token : 0u,
                                     status_qtd->token, reg32(op_, op_usbsts));
                    ehci_logs::error("dma phys=%x qh=%x qtd=%x asynclist=%x",
                                     static_cast<uint32_t>(memory_.physical()),
                                     page_physical(qh_page), page_physical(qtd_page),
                                     reg32(op_, op_asynclistaddr));
                }

                idle_qh(*head);
                dma_clean(head, sizeof(qh));

                if (!result.completed)
                    return result;

                if (data_qtd != nullptr) {
                    dma_invalidate(data_qtd, sizeof(qtd));

                    const uint32_t remaining = token_remaining(data_qtd->token);

                    result.transferred = length >= remaining ? length - remaining : 0;

                    if (data_in && data != nullptr)
                        dma_invalidate(data, length);
                }

                if (result.failed)
                    ehci_logs::error("transfer failed token=%x", status_qtd->token);

                return result;
            }

            /// One bulk transfer on the asynchronous schedule.  `toggle` is
            /// the endpoint's data toggle: the queue head is idle between
            /// transfers and does not carry it, so the caller owns the state
            /// and the transfer updates it for the next packet.
            ///
            /// Takes the transfer lock; callers that already hold it (a
            /// multi-stage BOT sequence) use bulk_locked.
            transfer_result bulk(uint8_t address, uint8_t endpoint, uint16_t max_packet,
                                 void* data, uint16_t length, bool data_in,
                                 bool& toggle) {
                astia::core::spinlock_guard guard(transfer_lock_);

                return bulk_locked(address, endpoint, max_packet, data, length, data_in,
                                   toggle);
            }

            transfer_result bulk_locked(uint8_t address, uint8_t endpoint,
                                        uint16_t max_packet, void* data, uint16_t length,
                                        bool data_in, bool& toggle) {
                transfer_result result{};

                qtd_index_ = 0;

                qtd* entry = next_qtd();

                if (entry == nullptr)
                    return result;

                fill_qtd(*entry, link_terminate, link_terminate,
                         make_token(data_in ? pid_in : pid_out, length, toggle),
                         physical_address(data));

                qh* head = queue_head(qh_bulk_slot);

                configure_qh(*head, address, endpoint, max_packet, speed_, false, false);

                if (data_in)
                    dma_clean_invalidate(data, length);
                else
                    dma_clean(data, length);

                result = transfer(*head, entry, entry);

                idle_qh(*head);
                dma_clean(head, sizeof(qh));

                if (result.completed && !result.failed) {
                    dma_invalidate(entry, sizeof(qtd));

                    const uint32_t remaining = token_remaining(entry->token);

                    result.transferred = length >= remaining ? length - remaining : 0;

                    // Every successful packet advances the sequence, short
                    // ones included; the next transfer continues it.
                    toggle = advance_data_toggle(toggle, result.transferred, max_packet);

                    if (data_in)
                        dma_invalidate(data, length);
                }

                return result;
            }

            /// Bulk-only transport INQUIRY against a mass-storage interface:
            /// command block out, inquiry data in, status block in.  This is
            /// the smallest real bulk round trip and proves the data path.
            bool bot_inquiry(uint8_t address, const endpoint_model& bulk_in,
                             const endpoint_model& bulk_out) {
                // The three stages of one BOT sequence must not interleave
                // with another transfer on this controller.
                astia::core::spinlock_guard guard(transfer_lock_);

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
                buffer[16] = 0;
                buffer[17] = 0;
                buffer[18] = 0;
                buffer[19] = 36;
                buffer[20] = 0;

                transfer_result step =
                    bulk_locked(address, bulk_out.number, bulk_out.max_packet_size,
                                buffer, 31, false, bulk_out_toggle_);

                if (!step.completed || step.failed || step.transferred != 31) {
                    ehci_logs::error("bulk CBW failed");

                    return false;
                }

                zero_bytes(buffer, data_bytes);

                // The IN endpoint's toggle is a persistent per-endpoint
                // sequence (USB 2.0 §5.8.5): the data stage continues it and
                // advances it per packet, and the CSW continues it again.
                // Nothing here re-seeds it - only a port reset does.
                step = bulk_locked(address, bulk_in.number, bulk_in.max_packet_size,
                                   buffer, 36, true, bulk_in_toggle_);

                if (!step.completed || step.failed || step.transferred != 36) {
                    ehci_logs::error("bulk inquiry data failed");

                    return false;
                }

                // Vendor and product strings start at byte 8 (8 bytes each).
                const uint32_t vendor = static_cast<uint32_t>(buffer[8]) |
                                        (static_cast<uint32_t>(buffer[9]) << 8) |
                                        (static_cast<uint32_t>(buffer[10]) << 16) |
                                        (static_cast<uint32_t>(buffer[11]) << 24);
                const uint32_t product = static_cast<uint32_t>(buffer[16]) |
                                         (static_cast<uint32_t>(buffer[17]) << 8) |
                                         (static_cast<uint32_t>(buffer[18]) << 16) |
                                         (static_cast<uint32_t>(buffer[19]) << 24);

                // The CSW buffer is a DMA target: it must be controller-visible
                // memory, never a stack address truncated into a qTD pointer.
                uint8_t* status = static_cast<uint8_t*>(page(descriptor_page));

                zero_bytes(status, 13);

                step = bulk_locked(address, bulk_in.number, bulk_in.max_packet_size,
                                   status, 13, true, bulk_in_toggle_);

                if (!step.completed || step.failed || step.transferred != 13) {
                    ehci_logs::error("bulk CSW failed");

                    return false;
                }

                const uint32_t signature = static_cast<uint32_t>(status[0]) |
                                           (static_cast<uint32_t>(status[1]) << 8) |
                                           (static_cast<uint32_t>(status[2]) << 16) |
                                           (static_cast<uint32_t>(status[3]) << 24);

                if (signature != 0x53425355u || status[12] != 0) {
                    ehci_logs::error("bulk status signature=%x status=%u", signature,
                                     status[12]);

                    return false;
                }

                ehci_logs::info("bulk inquiry vendor=%x product=%x", vendor, product);

                return true;
            }

            /// One interrupt IN transfer through the periodic schedule.
            /// `transferred` receives the byte count the device actually sent
            /// (a short packet ends the transfer early).
            bool interrupt_in(uint8_t address, uint8_t endpoint, uint16_t max_packet,
                              uint8_t interval, void* data, uint16_t length,
                              uint32_t& transferred) {
                astia::core::spinlock_guard guard(transfer_lock_);

                return interrupt_in_locked(address, endpoint, max_packet, interval, data,
                                           length, transferred, interrupt_toggle_);
            }

            bool interrupt_in_locked(uint8_t address, uint8_t endpoint,
                                     uint16_t max_packet, uint8_t interval, void* data,
                                     uint16_t length, uint32_t& transferred,
                                     bool& toggle) {
                transferred = 0;
                qtd_index_  = 0;

                qtd* entry = next_qtd();

                if (entry == nullptr)
                    return false;

                fill_qtd(*entry, link_terminate, link_terminate,
                         make_token(pid_in, length, toggle), physical_address(data));

                qh* head = queue_head(qh_interrupt_slot);

                configure_qh(*head, address, endpoint, max_packet, speed_, false, false);

                head->horizontal   = link_terminate;
                head->capabilities = interrupt_capabilities(speed_);

                idle_qh(*head);

                dma_clean(page(qtd_page), qtd_index_ * sizeof(qtd));
                dma_clean_invalidate(data, length);

                submit_qh(*head, physical_address(entry));
                dma_clean(head, sizeof(qh));

                if (!start_periodic(physical_address(head), interval)) {
                    ehci_logs::error("periodic schedule failed");
                    idle_qh(*head);
                    dma_clean(head, sizeof(qh));

                    return false;
                }

                bool completed = false;

                const astia::u32 hz       = astia::arch::timer_hz();
                const astia::u64 deadline = astia::arch::timer_ticks() + hz / 2;

                while (true) {
                    dma_invalidate(entry, sizeof(qtd));

                    if (!token_active(entry->token)) {
                        completed = true;

                        break;
                    }

                    if (astia::arch::timer_ticks() > deadline)
                        break;

                    astia::arch::cpu::relax();
                }

                stop_periodic();
                idle_qh(*head);
                dma_clean(head, sizeof(qh));

                dma_invalidate(entry, sizeof(qtd));

                if (!completed || token_failed(entry->token))
                    return false;

                dma_invalidate(data, length);

                const uint32_t remaining = token_remaining(entry->token);

                transferred = length > remaining ? length - remaining : 0;
                toggle      = advance_data_toggle(toggle, transferred, max_packet);

                return true;
            }

            bool start_periodic(uint32_t qh_physical, uint8_t interval) {
                auto* frames = static_cast<uint32_t*>(page(frame_page));

                for (unsigned i = 0; i < frame_list_entries; ++i) {
                    frames[i] = link_terminate;
                }

                unsigned step = 1;

                if (speed_ == speed_high) {
                    // bInterval encodes 2^(n-1) microframes; the frame list
                    // advances once every 8 microframes.
                    const unsigned microframes =
                        interval == 0 ? 1u : (1u << ((interval - 1) & 0x1fu));

                    step = microframes / 8;

                    if (step == 0)
                        step = 1;
                }
                else if (interval > 0) {
                    step = interval;
                }

                if (step > frame_list_entries)
                    step = frame_list_entries;

                for (unsigned i = 0; i < frame_list_entries; i += step) {
                    frames[i] = qh_physical | link_type_qh;
                }

                dma_clean(frames, frame_list_entries * sizeof(uint32_t));

                reg32(op_, op_periodiclistbase) = page_physical(frame_page);
                reg32(op_, op_usbcmd) = reg32(op_, op_usbcmd) | cmd_periodic_enable;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(op_, op_usbsts) & sts_periodic_status) != 0)
                        return true;

                    astia::arch::cpu::relax();
                }

                // The schedule never reported active: clear PSE so the next
                // attempt starts from a known state.
                reg32(op_, op_usbcmd) = reg32(op_, op_usbcmd) & ~cmd_periodic_enable;

                return false;
            }

            void stop_periodic() {
                reg32(op_, op_usbcmd) = reg32(op_, op_usbcmd) & ~cmd_periodic_enable;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if ((reg32(op_, op_usbsts) & sts_periodic_status) == 0)
                        return;

                    astia::arch::cpu::relax();
                }
            }

            bool enumerate_device(unsigned port, uint8_t speed) {
                (void) port;

                // A port reset returns every endpoint's data toggle to
                // DATA0 (USB 2.0 §5.8.5), which is where the sequence for
                // this device starts.
                bulk_in_toggle_   = false;
                bulk_out_toggle_  = false;
                interrupt_toggle_ = false;

                const usb_speed protocol_speed = speed == speed_high  ? usb_speed::high
                                                 : speed == speed_low ? usb_speed::low
                                                                      : usb_speed::full;
                uint8_t*        descriptor = static_cast<uint8_t*>(page(descriptor_page));

                zero_bytes(descriptor, descriptor_bytes);

                uint8_t max_packet = speed == speed_high ? 64 : 8;

                transfer_result result = control(
                    0, max_packet, get_descriptor_request(descriptor_device, 0, 8),
                    descriptor, 8, true);

                if (!result.completed || result.failed || result.transferred < 8) {
                    ehci_logs::error("device descriptor (8) failed");

                    return false;
                }

                max_packet = descriptor[7];

                if (!valid_packet_size0(max_packet, protocol_speed)) {
                    ehci_logs::error("invalid ep0 packet size %u", max_packet);

                    return false;
                }

                const uint8_t address = next_address_++;

                result = control(0, max_packet, set_address_request(address), nullptr, 0,
                                 false);

                if (!result.completed || result.failed) {
                    ehci_logs::error("set address failed");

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
                    ehci_logs::error("device descriptor parse failed");

                    return false;
                }

                ehci_logs::info("device vid=%x pid=%x class=%u", device.vendor_id,
                                device.product_id, device.device_class);

                zero_bytes(descriptor, descriptor_bytes);

                result = control(address, max_packet, get_configuration_request(),
                                 descriptor, 9, true);

                if (!result.completed || result.failed || result.transferred < 9) {
                    ehci_logs::error("configuration header failed");

                    return false;
                }

                const uint16_t total = le16(descriptor + 2);

                if (total < 9 || total > descriptor_bytes) {
                    ehci_logs::error("configuration length %u unsupported", total);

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
                    ehci_logs::error("configuration parse failed");

                    return false;
                }

                result = control(address, max_packet,
                                 set_configuration_request(configuration.value), nullptr,
                                 0, false);

                if (!result.completed || result.failed) {
                    ehci_logs::error("set configuration failed");

                    return false;
                }

                ehci_logs::info("device configured interfaces=%u",
                                configuration.interface_descriptors);

                active_address_    = address;
                active_max_packet_ = max_packet;

                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (item.interface_class != hid::class_hid)
                        continue;

                    active_interface_ = item;

                    if (!publish_function(
                            port, device, item, astia::hw::usb_function_kind::hid,
                            static_cast<astia::hw::usb_function_host*>(this), 0)) {
                        ehci_logs::error("HID function publish failed");

                        return true;
                    }

                    if (!bind_function()) {
                        ehci_logs::error("HID class bind failed");

                        return true;
                    }

                    ehci_logs::info("HID class bound interface=%u", item.number);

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
                        ehci_logs::info("mass-storage bulk path ok");

                    return true;
                }

                // Vendor-specific interfaces (WLAN adapters and the like) are
                // published as functions so a class driver owned by another
                // module can bind to them and run transfers through the host
                // view.
                for (unsigned index = 0; index < configuration.interface_descriptors;
                     ++index) {
                    const interface_model& item = configuration.interfaces[index];

                    if (item.interface_class != 0xff)
                        continue;

                    active_interface_ = item;

                    if (!publish_function(
                            port, device, item, astia::hw::usb_function_kind::unknown,
                            static_cast<astia::hw::usb_function_host*>(this), 0)) {
                        ehci_logs::error("vendor function publish failed");

                        return true;
                    }

                    if (!bind_function())
                        ehci_logs::info("no class driver for vendor interface=%u",
                                        item.number);

                    return true;
                }

                ehci_logs::info("no class driver for the attached device");

                return true;
            }

            // ---- USB function publication and class binding ----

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

                if (usb_node_) {
                    usb_node_->detach();

                    usb_node_ = {};
                }
            }

            bool publish_function(uint8_t port, const device_descriptor& device,
                                  const interface_model&        item,
                                  astia::hw::usb_function_kind  kind,
                                  astia::hw::usb_function_host* host, uint64_t protocol) {
                detach_function();

                usb_node_ = astia::hw::make_usb_device("usb:ehci", next_usb_identity_++);

                if (!usb_node_)
                    return false;

                // describe() runs when the node is published, so the ids must
                // be in place before it joins the bus.
                usb_node_->vendor_id       = device.vendor_id;
                usb_node_->product_id      = device.product_id;
                usb_node_->device_class    = device.device_class;
                usb_node_->device_subclass = device.device_subclass;
                usb_node_->device_protocol = device.device_protocol;

                if (!usb_bus().add_child(usb_node_)) {
                    usb_node_ = {};

                    return false;
                }

                function_node_ = astia::hw::make_usb_function(
                    "usb:ehci:f0", usb_node_->identity(), kind);
                if (!function_node_) {
                    detach_function();

                    return false;
                }

                // Store the function_host subobject, not the most-derived
                // controller: class drivers cast the opaque context straight
                // to function_host* and a secondary base needs the
                // adjustment.
                function_node_->context(static_cast<function_host*>(this));
                function_node_->host(host);
                function_node_->argument(static_cast<astia::u64>(port) | (protocol << 8));

                function_node_->vendor_id          = device.vendor_id;
                function_node_->product_id         = device.product_id;
                function_node_->interface_class    = item.interface_class;
                function_node_->interface_subclass = item.interface_subclass;
                function_node_->interface_protocol = item.interface_protocol;

                if (!usb_node_->add_child(function_node_)) {
                    function_node_ = {};

                    detach_function();

                    return false;
                }

                // SetConfiguration starts a new session: no endpoint keeps
                // its data toggle from the previous one.
                reset_function_toggles();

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
                auto operation =
                    astia::di::current()
                        .resolve<astia::hw::driver_registry>()
                        ->bind_device(
                            static_cast<astia::mm::shptr<astia::hw::device_info>&&>(
                                candidate),
                            active_function_);

                unsigned spins = 0;

                while (!operation.done() && operation.resume() && ++spins < 1000000) {
                }

                if (!operation.done()) {
                    ehci_logs::error("bind did not finish");

                    return false;
                }

                const astia::i64* bound = operation.value();

                if (bound == nullptr || *bound != 0) {
                    ehci_logs::error("bind result=%d",
                                     bound != nullptr ? static_cast<int>(*bound) : -1);

                    return false;
                }

                return true;
            }

            /// Class-driver start callback: the HID driver's start() asks the
            /// controller to bring the function it matched up.  The bring-up
            /// keeps to class control transfers (boot protocol selection and
            /// one input report), which run synchronously during boot.
            int host_start_function(int protocol, uint8_t port) override {
                (void) port;

                // The HID class driver is the only class registered by this
                // module and its protocol enum starts at zero.
                if (protocol != 0)
                    return -95;

                const setup_packet boot_protocol{0x21, 0x0b, 0, active_interface_.number,
                                                 0};
                transfer_result    request = control(active_address_, active_max_packet_,
                                                     boot_protocol, nullptr, 0, false);

                if (!request.completed || request.failed) {
                    ehci_logs::info("boot protocol request failed");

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
                    ehci_logs::info("idle rate request failed");

                    return -95;
                }

                const uint8_t* report =
                    static_cast<const uint8_t*>(page(descriptor_page));

                zero_bytes(const_cast<uint8_t*>(report), 8);

                const setup_packet get_report{0xa1, 0x01, static_cast<uint16_t>(0x0100),
                                              active_interface_.number, 8};

                request = control(active_address_, active_max_packet_, get_report,
                                  const_cast<uint8_t*>(report), 8, true);

                if (!request.completed || request.failed || request.transferred < 8) {
                    ehci_logs::info("input report request failed");

                    return -95;
                }

                hid::boot_report decoded{};

                if (hid::decode_boot_report(report, 8, decoded) !=
                    hid::report_status::accepted) {
                    ehci_logs::info("input report malformed");

                    return -95;
                }

                ehci_logs::info("HID report modifiers=%x keys=%x %x %x %x %x %x",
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

                uint32_t interrupt_transferred = 0;

                if (!interrupt_in(active_address_, interrupt->number,
                                  interrupt->max_packet_size, interrupt->interval,
                                  interrupt_report, 8, interrupt_transferred)) {
                    ehci_logs::info("interrupt transfer failed");

                    return 0;
                }

                hid::boot_report interrupt_model{};

                if (hid::decode_boot_report(interrupt_report, 8, interrupt_model) ==
                    hid::report_status::accepted) {
                    ehci_logs::info(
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

            // ---- public transfer view (astia::hw::usb_function_host) ----

            astia::usz endpoint_count() const override {
                return active_interface_.endpoint_count;
            }

            bool endpoint_at(astia::usz                    index,
                             astia::hw::usb_endpoint_info& out) const override {
                if (index >= active_interface_.endpoint_count)
                    return false;

                const endpoint_model& source = active_interface_.endpoints[index];

                out            = {};
                out.address    = source.address;
                out.max_packet = source.max_packet_size;
                out.interval   = source.interval;
                out.direction  = source.in ? astia::hw::usb_direction::in
                                           : astia::hw::usb_direction::out;

                switch (source.type) {
                case transfer_type::isochronous:
                    out.type = astia::hw::usb_transfer_type::isochronous;
                    break;
                case transfer_type::bulk:
                    out.type = astia::hw::usb_transfer_type::bulk;
                    break;
                case transfer_type::interrupt:
                    out.type = astia::hw::usb_transfer_type::interrupt;
                    break;
                default:
                    out.type = astia::hw::usb_transfer_type::control;

                    break;
                }

                return true;
            }

            astia::i64 control(const astia::hw::usb_setup& setup, void* data,
                               astia::usz               length,
                               astia::hw::usb_direction direction) override {
                // The setup packet's wLength describes the data stage: a
                // mismatch would make the device expect other bytes than the
                // transfer carries.
                if (length > 0xffffu || setup.length != length)
                    return -22; // EINVAL

                const setup_packet request{setup.request_type, setup.request, setup.value,
                                           setup.index,
                                           static_cast<uint16_t>(setup.length)};

                const transfer_result result =
                    control(active_address_, active_max_packet_, request, data,
                            static_cast<uint16_t>(length),
                            direction == astia::hw::usb_direction::in);

                if (!result.completed || result.failed)
                    return -5; // EIO

                return static_cast<astia::i64>(result.transferred);
            }

            astia::i64 bulk(uint8_t address, void* data, astia::usz length) override {
                astia::core::spinlock_guard guard(transfer_lock_);

                const endpoint_model* endpoint = endpoint_for(address);

                if (endpoint == nullptr || length > 0xffffu ||
                    (data == nullptr && length != 0))
                    return -19; // ENODEV

                bool& toggle = function_toggle(address);

                const transfer_result result = bulk_locked(
                    active_address_, endpoint->number, endpoint->max_packet_size, data,
                    static_cast<uint16_t>(length), endpoint->in, toggle);

                if (!result.completed || result.failed)
                    return -5;

                return static_cast<astia::i64>(result.transferred);
            }

            /// Interrupt IN only: the endpoint must be an IN endpoint.
            astia::i64 interrupt(uint8_t address, void* data,
                                 astia::usz length) override {
                astia::core::spinlock_guard guard(transfer_lock_);

                const endpoint_model* endpoint = endpoint_for(address);

                if (endpoint == nullptr || !endpoint->in || length > 0xffffu ||
                    (data == nullptr && length != 0))
                    return -19;

                uint32_t transferred = 0;

                if (!interrupt_in_locked(active_address_, endpoint->number,
                                         endpoint->max_packet_size, endpoint->interval,
                                         data, static_cast<uint16_t>(length), transferred,
                                         function_toggle(address)))
                    return -5;

                return static_cast<astia::i64>(transferred);
            }

            const endpoint_model* endpoint_for(uint8_t address) const {
                for (unsigned index = 0; index < active_interface_.endpoint_count;
                     ++index) {
                    const endpoint_model& endpoint = active_interface_.endpoints[index];

                    if (endpoint.address == address)
                        return &endpoint;
                }

                return nullptr;
            }

            /// Data toggle for the public host view, tracked per endpoint
            /// address: the queue head is idle between transfers and does not
            /// carry the sequence, and a new configuration restarts it.
            bool& function_toggle(uint8_t address) {
                for (endpoint_toggle& entry : function_toggles_) {
                    if (entry.used && entry.address == address)
                        return entry.toggle;
                }

                for (endpoint_toggle& entry : function_toggles_) {
                    if (!entry.used) {
                        entry.address = address;
                        entry.used    = true;

                        return entry.toggle;
                    }
                }

                // Every endpoint of the interface fits; a stale address from
                // an earlier configuration is the only way to get here, so
                // recycle a slot instead of failing the transfer.
                function_toggles_[0] = {address, false, true};

                return function_toggles_[0].toggle;
            }

            void reset_function_toggles() {
                for (endpoint_toggle& entry : function_toggles_) {
                    entry = {};
                }
            }

            volatile uint8_t*                         base_ = nullptr;
            volatile uint8_t*                         op_   = nullptr;
            astia::mm::dma_buffer                     memory_{};
            astia::mm::shptr<astia::hw::usb_device>   usb_node_{};
            astia::mm::shptr<astia::hw::usb_function> function_node_{};
            astia::hw::device_handle                  active_function_{};
            interface_model                           active_interface_{};
            unsigned                                  ports_             = 0;
            unsigned                                  qtd_index_         = 0;
            uint8_t                                   next_address_      = 1;
            uint8_t                                   speed_             = speed_high;
            uint8_t                                   active_address_    = 0;
            uint8_t                                   active_max_packet_ = 64;
            astia::u32                                next_usb_identity_ = 0;
            endpoint_toggle                           function_toggles_[max_endpoints]{};
            astia::core::spinlock                     transfer_lock_{};
            bool                                      bulk_in_toggle_     = false;
            bool                                      bulk_out_toggle_    = false;
            bool                                      interrupt_toggle_   = false;
            bool                                      port_power_control_ = false;
        };
    } // namespace

    namespace {
        // The class binding stores a function_host pointer in the USB
        // topology, which outlives a probe: controllers live in module BSS.
        alignas(controller) unsigned char controller_storage[controller_slots]
                                                            [sizeof(controller)];
        controller* controller_instances[controller_slots]{};
        uintptr_t   controller_bases[controller_slots]{};

        controller* controller_for(uintptr_t base) {
            for (unsigned index = 0; index < controller_slots; ++index) {
                if (controller_instances[index] != nullptr &&
                    controller_bases[index] == base)
                    return controller_instances[index];
            }

            for (unsigned index = 0; index < controller_slots; ++index) {
                if (controller_instances[index] != nullptr)
                    continue;

                controller_bases[index]     = base;
                controller_instances[index] = new (controller_storage[index]) controller;

                return controller_instances[index];
            }

            return nullptr;
        }

        /// Binds to the EHCI nodes the platform bus publishes.  The base is
        /// the device's first reg range, so the same driver serves the A10
        /// device tree and the port's board-table fallback.
        class platform_driver final : public astia::hw::driver {
            public:
            const char* name() const override {
                return "ehci-sun4i";
            }

            bool match(const astia::hw::device_info& info) const override {
                const auto* platform = astia::hw::platform_device_info::get(info);

                return platform != nullptr &&
                       platform->compatible_is("allwinner,sun4i-a10-ehci");
            }

            astia::core::task<astia::i64>
            probe(const astia::hw::device_info& info) override {
                const auto* platform = astia::hw::platform_device_info::get(info);

                if (platform == nullptr || platform->range_count() == 0)
                    co_return -ENODEV;

                const astia::hw::platform_range range = platform->range(0);

                // The range comes from the untrusted device tree: require a
                // 32-bit base with room for the whole register block, and on
                // the A10 keep it inside the identity-mapped device window
                // (never the RAM the kernel itself lives in).
                if (range.base > 0xffffffffull || range.size < ehci_min_window ||
                    range.base + range.size < range.base)
                    co_return -ENODEV;

#if defined(ASTIA_USB_EHCI_SUN4I)
                if (range.base < astia::plat::sun4i::device_window_base ||
                    range.base + range.size > astia::plat::sun4i::ram_base)
                    co_return -ENODEV;
#endif

                const uintptr_t base     = static_cast<uintptr_t>(range.base);
                controller*     instance = controller_for(base);

                if (instance == nullptr || !instance->start(base)) {
                    ehci_logs::error("EHCI unavailable at 0x%x",
                                     static_cast<unsigned>(range.base));

                    co_return -ENODEV;
                }

                const int found = instance->enumerate_ports();

                ehci_logs::info("enumeration finished devices=%d", found);

                co_return 0;
            }

            astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
                co_return 0;
            }

            astia::core::task<void> stop(const astia::hw::device_info&) override {
                co_return astia::error_t::enone;
            }

            astia::core::task<void> remove(const astia::hw::device_info&) override {
                co_return astia::error_t::enone;
            }
        };

        platform_driver platform_driver_instance;

        /// Keeps the PCI BAR mapping alive for each controller instance: the
        /// controller registers are used for the module's lifetime.
        astia::hw::pci_mmio_region controller_regions[controller_slots];

        unsigned controller_slot(const controller* instance) {
            for (unsigned index = 0; index < controller_slots; ++index) {
                if (controller_instances[index] == instance)
                    return index;
            }

            return controller_slots;
        }

        /// Binds the PCI EHCI function so its root ports can be routed
        /// between the controller and the UHCI/OHCI companions.
        class pci_driver final : public astia::hw::driver {
            public:
            const char* name() const override {
                return "ehci-pci";
            }

            bool match(const astia::hw::device_info& info) const override {
                const auto* pci = astia::hw::pci_device_info::get(info);

                if (pci == nullptr)
                    return false;

                const astia::hw::pci_device& device = pci->device();

                return device.class_code == 0x0c && device.subclass == 0x03 &&
                       device.programming_interface == 0x20 && device.bar_count > 0 &&
                       device.bars[0].present &&
                       device.bars[0].kind == astia::hw::pci_bar_kind::memory;
            }

            astia::core::task<astia::i64>
            probe(const astia::hw::device_info& info) override {
                const auto* pci = astia::hw::pci_device_info::get(info);

                if (pci == nullptr)
                    co_return -ENODEV;

                auto* stable =
                    astia::di::current().resolve<astia::hw::pci_registry>()->find(
                        pci->device().bdf);

                if (stable == nullptr)
                    co_return -ENODEV;

                astia::hw::pci_mmio_region region;

                if (!region.acquire(*stable, 0))
                    co_return -ENODEV;

                const uintptr_t base = static_cast<uintptr_t>(region.base());

                if (base == 0 || region.length() < ehci_min_window)
                    co_return -ENODEV;

                controller* instance = controller_for(base);

                if (instance == nullptr || !instance->start(base)) {
                    ehci_logs::error("EHCI PCI unavailable");

                    co_return -ENODEV;
                }

                const unsigned slot = controller_slot(instance);

                if (slot >= controller_slots)
                    co_return -ENODEV;

                controller_regions[slot] =
                    static_cast<astia::hw::pci_mmio_region&&>(region);

                const int found = instance->enumerate_ports();

                ehci_logs::info("enumeration finished devices=%d", found);

                co_return 0;
            }

            astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
                co_return 0;
            }

            astia::core::task<void> stop(const astia::hw::device_info&) override {
                co_return astia::error_t::enone;
            }

            astia::core::task<void> remove(const astia::hw::device_info&) override {
                co_return astia::error_t::enone;
            }
        };

        pci_driver pci_driver_instance;
    } // namespace

    int register_pci_driver() {
        astia::hw::driver_handle handle{};

        return static_cast<int>(
            astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
                pci_driver_instance, handle, astia::hw::kernel_owner,
                astia::hw::driver_resource_mmio));
    }

    int register_platform_driver() {
        astia::hw::driver_handle handle{};

        return static_cast<int>(
            astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
                platform_driver_instance, handle, astia::hw::kernel_owner,
                astia::hw::driver_resource_mmio));
    }
} // namespace astia::usb::ehci
