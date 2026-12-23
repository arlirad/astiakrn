#include "musb.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/otg_platform.hpp>
#include <astia/dev/tty_input.hpp>
#include <astia/dev/usb_acm.hpp>
#include <astia/log.hpp>

#if defined(ASTIA_MUSB_HOST_TEST)
// The host unit test supplies the register file instead of real MMIO.
namespace astia::usb::musb::test_hw {
    u8   read8(u32 offset);
    void write8(u32 offset, u8 value);
    u16  read16(u32 offset);
    void write16(u32 offset, u16 value);
    u8   fifo_read(u32 ep);
    void fifo_write(u32 ep, u8 value);
} // namespace astia::usb::musb::test_hw
#endif

// Allwinner A10 OTG (MUSB) peripheral-mode driver with a CDC-ACM function.
//
// Sources: A10 User Manual "USB", U-Boot's drivers/usb/musb-new/ (sunxi.c,
// musb_core.c, musb_gadget.c, musb_gadget_ep0.c, musb_regs.h) and
// drivers/phy/allwinner/phy-sun4i-usb.c.
//
// PHY0 is the OTG PHY.  Unlike PHY1/PHY2 (the two EHCI host ports) it needs
// its own 45 ohm calibration.  The A10 has no PHY0 dual-route register - that
// exists only from the A31 on - so the OTG PHY belongs to MUSB and there is no
// routing bit to program.  The tablet's only external USB port is this one: a
// peripheral-mode MUSB function gives it a debug console that does not need
// the LCD.
//
// The controller is serviced from its own interrupt line (IRQ 38 on the A10),
// attached through the platform's OTG hook.  EP0 transfers use bounded waits
// inside the handler: the host polls a control endpoint within microseconds,
// and a timeout is logged rather than wedging the IRQ.
namespace astia::usb::musb {
    namespace {
#if defined(ASTIA_MUSB_HOST_TEST)
        struct quiet_logs {
            template <typename... args_type>
            static void info(const char*, args_type&&...) {}
        };

        using musb_logs = quiet_logs;
#else
        using musb_logs = astia::log::context<"usb">::child<"musb">;
#endif

        constexpr u32 musb_base  = 0x01c13000;
        constexpr u32 phy_base   = 0x01c13400;
        constexpr u32 ccu_base   = 0x01c20000;
        constexpr u32 sramc_base = 0x01c00000;

        // CCU registers; the platform clock code owns the same bits.
        constexpr u32 ccu_ahb_gate0       = 0x060;
        constexpr u32 ccu_usb_clock_reset = 0x0cc;
        constexpr u32 ahb_gate0_otg       = 1u << 0;
        constexpr u32 usb_clock_phy       = 1u << 8;
        constexpr u32 usb_reset_phy0      = 1u << 0; // 1 = held in reset

        // USB PHY control: a shift interface shared by the three PHYs.
        constexpr u32 phy_ctl            = 0x04;
        constexpr u32 phy_ctl_data       = 1u << 7;
        constexpr u32 phy_ctl_addr_shift = 8;

        constexpr u32 phy_res45_cal_en      = 0x0c;
        constexpr u32 phy_tx_amplitude_tune = 0x20;
        constexpr u32 phy_tx_magnitude      = 1u << 2;
        constexpr u32 phy_tx_rate           = 1u << 4;
        constexpr u32 phy_discon_th_sel     = 0x2a;
        constexpr u32 phy_discon_thresh     = 3; // sun4i_a10_cfg disc_thresh

        constexpr u32 sramc_cfg    = 0x04;
        constexpr u32 sramc_usb_8k = 1u << 0;

        // The free-running PIT counter, for delays that must not depend on
        // the (historically non-monotonic) nanosecond conversion.
        constexpr u32 pit_base       = 0x01c20c00;
        constexpr u32 pit_timer1_cur = 0x28;

        // ---- endpoint assignments ----
        constexpr u32 ep_control = 0;
        constexpr u32 ep_notify  = 1; // interrupt IN, ACM notifications
        constexpr u32 ep_in      = 2; // bulk IN, ACM data to the host
        constexpr u32 ep_out     = 3; // bulk OUT, ACM data from the host

        constexpr u32 ep0_packet      = 64;
        constexpr u32 data_packet     = 512; // wMaxPacketSize of the data endpoints
        constexpr u32 notify_packet   = 16;
        constexpr u32 notify_interval = 10;

        // ---- descriptors ----
        constexpr u8 device_descriptor[] = {
            0x12, 0x01, 0x00, 0x02, 0x02, 0x00, 0x00, 0x40, 0x6b,
            0x1d, 0x04, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        };

        // clang-format off
        constexpr u8 config_descriptor[] = {
            // configuration: 2 interfaces, bus powered, 100 mA
            0x09, 0x02, 0x43, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32,
            // communication interface: ACM
            0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,
            // header functional descriptor (CDC 1.10)
            0x05, 0x24, 0x00, 0x10, 0x01,
            // call management: no capabilities, data interface 1
            0x05, 0x24, 0x01, 0x00, 0x01,
            // abstract control management: line coding + serial state
            0x04, 0x24, 0x02, 0x02,
            // union: communication interface 0, data interface 1
            0x05, 0x24, 0x06, 0x00, 0x01,
            // notification endpoint: interrupt IN
            0x07, 0x05, 0x81, 0x03, 0x10, 0x00, 0x0a,
            // data interface
            0x09, 0x04, 0x01, 0x00, 0x02, 0x0a, 0x00, 0x00, 0x00,
            // bulk IN
            0x07, 0x05, 0x82, 0x02, 0x00, 0x02, 0x00,
            // bulk OUT
            0x07, 0x05, 0x03, 0x02, 0x00, 0x02, 0x00,
        };
        // clang-format on

        constexpr u8 qualifier_descriptor[] = {
            0x0a, 0x06, 0x00, 0x02, 0x02, 0x00, 0x00, 0x40, 0x01, 0x00,
        };

        constexpr u8 language_descriptor[] = {0x04, 0x03, 0x09, 0x04};

        constexpr u8 serial_state_notification[] = {
            0xa1, 0x20, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x03, 0x00,
        };

        constexpr u8 line_coding[7]{};

        // ---- MMIO ----
        template <typename T>
        volatile T* at(u32 address) {
            return reinterpret_cast<volatile T*>(static_cast<__UINTPTR_TYPE__>(address));
        }

        u8 read8(u32 offset) {
#if defined(ASTIA_MUSB_HOST_TEST)
            return test_hw::read8(offset);
#else
            return *at<u8>(musb_base + offset);
#endif
        }

        void write8(u32 offset, u8 value) {
#if defined(ASTIA_MUSB_HOST_TEST)
            test_hw::write8(offset, value);
#else
            *at<u8>(musb_base + offset) = value;
#endif
        }

        u16 read16(u32 offset) {
#if defined(ASTIA_MUSB_HOST_TEST)
            return test_hw::read16(offset);
#else
            return *at<u16>(musb_base + offset);
#endif
        }

        void write16(u32 offset, u16 value) {
#if defined(ASTIA_MUSB_HOST_TEST)
            test_hw::write16(offset, value);
#else
            *at<u16>(musb_base + offset) = value;
#endif
        }

        u8 fifo_read(u32 ep) {
#if defined(ASTIA_MUSB_HOST_TEST)
            return test_hw::fifo_read(ep);
#else
            return *at<u8>(musb_base + ep * 4);
#endif
        }

        void fifo_write(u32 ep, u8 value) {
#if defined(ASTIA_MUSB_HOST_TEST)
            test_hw::fifo_write(ep, value);
#else
            *at<u8>(musb_base + ep * 4) = value;
#endif
        }

        void select_ep(u32 ep) {
            write8(reg_index, static_cast<u8>(ep));
        }

        volatile u32* ccu_reg(u32 offset) {
            return at<u32>(ccu_base + offset);
        }

        /// Short bus settle after a clock or PHY reconfiguration.
        void settle() {
            for (u32 spin = 0; spin < 1000; ++spin) {
                __asm__ volatile("" ::: "memory");
            }
        }

        /// Wait on the free-running PIT down-counter (24 MHz): independent of
        /// the nanosecond clock and of any timer callback.
        void wait_pit_ticks(u32 ticks) {
            const u32 start = *at<u32>(pit_base + pit_timer1_cur);

            while (true) {
                const u32 now = *at<u32>(pit_base + pit_timer1_cur);

                if (start - now >= ticks)
                    return;
            }
        }

        /// Shift one bit into a PHY: present the address and data, then
        /// pulse the PHY's clock bit.  Mirrors the platform USB PHY code.
        void phy_write_bit(u32 phy, u32 address, u32 value) {
            volatile u32* const ctl = at<u32>(phy_base + phy_ctl);

            u32 word = *ctl;

            word &= ~(0xffu << phy_ctl_addr_shift);
            word |= address << phy_ctl_addr_shift;
            *ctl = word;

            // The data bit and the clock strobe live in the register's low
            // byte; touch only that byte so the address just written is
            // never read back and rewritten.
            volatile u8* const low = reinterpret_cast<volatile u8*>(ctl);

            u8 byte = *low;

            byte = value != 0 ? static_cast<u8>(byte | phy_ctl_data)
                              : static_cast<u8>(byte & ~phy_ctl_data);

            const u32 clock = 1u << (phy * 2);

            *low = static_cast<u8>(byte & ~clock);
            *low = static_cast<u8>(byte | clock);
            *low = static_cast<u8>(byte & ~clock);
        }

        /// The PHY register address advances with every data bit.
        void phy_write(u32 phy, u32 address, u32 value, unsigned length) {
            for (unsigned bit = 0; bit < length; ++bit) {
                phy_write_bit(phy, address + bit, (value >> bit) & 1u);
            }
        }

        void bring_up_otg() {
            *ccu_reg(ccu_ahb_gate0) |= ahb_gate0_otg;
            *ccu_reg(ccu_usb_clock_reset) |= usb_clock_phy;
            *ccu_reg(ccu_usb_clock_reset) &= ~usb_reset_phy0;

            settle();

            // PHY0: 45 ohm calibration (OTG-specific), transmit magnitude and
            // rate, disconnect threshold.  The host PHYs only take the shared
            // tuning, so this is the first place the OTG PHY is configured.
            phy_write(0, phy_res45_cal_en, 1, 1);
            phy_write(0, phy_tx_amplitude_tune, phy_tx_magnitude | phy_tx_rate, 5);
            phy_write(0, phy_discon_th_sel, phy_discon_thresh, 2);

            // PHY0 on the A10 is dedicated to MUSB (the SoC has no PHY0
            // dual-route register), so there is no routing bit to set.

            // 8 KiB MUSB FIFO mode in the SRAM controller.
            volatile u32* const sramc = at<u32>(sramc_base + sramc_cfg);

            *sramc = (*sramc & ~0x3u) | sramc_usb_8k;

            // ISCR: D+/D- and ID pull-ups, force the ID pin to B-device and
            // VBUS to valid, clear the pending change latches.
            volatile u32* const iscr = at<u32>(musb_base + reg_iscr);

            u32 value = *iscr;

            value |= iscr_dpdm_pullup | iscr_id_pullup;
            value |= 3u << iscr_force_id;
            value |= 3u << iscr_force_vbus;
            value &= ~iscr_change_bits;
            *iscr = value;

            settle();
        }

        struct setup_packet {
            u8  type;
            u8  request;
            u16 value;
            u16 index;
            u16 length;
        };

        constexpr u8 request_get_status        = 0x00;
        constexpr u8 request_clear_feature     = 0x01;
        constexpr u8 request_set_feature       = 0x03;
        constexpr u8 request_set_address       = 0x05;
        constexpr u8 request_get_descriptor    = 0x06;
        constexpr u8 request_get_configuration = 0x08;
        constexpr u8 request_set_configuration = 0x09;
        constexpr u8 request_get_interface     = 0x0a;
        constexpr u8 request_set_interface     = 0x0b;

        constexpr u8 descriptor_device    = 0x01;
        constexpr u8 descriptor_config    = 0x02;
        constexpr u8 descriptor_string    = 0x03;
        constexpr u8 descriptor_qualifier = 0x06;

        constexpr u8 acm_set_line_coding  = 0x20;
        constexpr u8 acm_get_line_coding  = 0x21;
        constexpr u8 acm_set_control_line = 0x22;

        // The CDC-ACM function and the control endpoint state machine.
        class gadget {
            public:
            bool start();
            void service();
            void pump();
            void stop();

            private:
            // ---- control endpoint ----
            void handle_reset();
            void ep0_service();
            void handle_setup(const setup_packet& setup);
            void ep0_send(const u8* data, u32 length);
            void ep0_status();
            void ep0_out_data();
            void ep0_stall();
            void ep0_wait_rx_clear();
            void ep0_wait_tx_clear();

            // ---- data endpoints ----
            void configure_endpoints();
            void deconfigure_endpoints();
            void service_tx();
            void service_rx();
            void service_notify();

            u32 _control_length = 0;
            u32 _timeout_logs   = 0;

            u8  _out_buffer[ep0_packet]{};
            u32 _out_expected = 0;

            u8   _address       = 0;
            bool _host_attached = false;

            bool _configured     = false;
            bool _notify_pending = false;
            bool _tx_in_flight   = false;

#if defined(ASTIA_MUSB_HOST_TEST)
            public:
            void test_reset() {
                _control_length = 0;
                _out_expected   = 0;
                _address        = 0;
                _host_attached  = false;
                _configured     = false;
                _notify_pending = false;
                _tx_in_flight   = false;
                _timeout_logs   = 0;
            }

            bool test_configured() const {
                return _configured;
            }
#endif
        };

        bool gadget::start() {
            // Disconnect first: the host still owns the fastboot gadget
            // U-Boot left behind, and re-initialising the core underneath it
            // leaves the port in a state where the pull-up never reconnects.
            // Dropping D+ is the only re-enumeration a peripheral can force.
            const u8 inherited_power = read8(reg_power);

            _host_attached = (read8(reg_devctl) & devctl_vbus) == devctl_vbus;

            write8(reg_power, static_cast<u8>(inherited_power & ~power_softconn));

            *at<u32>(musb_base + reg_iscr) &= ~iscr_dpdm_pullup;

            wait_pit_ticks(2400000u); // 100 ms off

            // PHY0 is already configured by the loader when a host has been
            // talking to the fastboot gadget (U-Boot runs its own MUSB gadget
            // before jumping here).  Re-running the bit-bang sequence while
            // the host is attached leaves the PHY unable to re-assert D+,
            // so only a cold port - no VBUS at entry - is initialised here.
            if (!_host_attached)
                bring_up_otg();

            const u8 devctl = read8(reg_devctl);

            musb_logs::info("otg devctl=%x", static_cast<unsigned>(devctl));

            if ((devctl & devctl_hm) != 0)
                musb_logs::info("otg host-mode cable (A device)");

            // The core must be reachable before anything is programmed: a
            // read of the indexed capability registers is the probe.
            select_ep(0);

            const u8 epinfo     = read8(reg_epinfo);
            const u8 raminfo    = read8(reg_raminfo);
            const u8 configdata = read8(reg_configdata);

            musb_logs::info("otg devctl=%x epinfo=%x raminfo=%x config=%x",
                            static_cast<unsigned>(devctl), static_cast<unsigned>(epinfo),
                            static_cast<unsigned>(raminfo),
                            static_cast<unsigned>(configdata));

            musb_logs::info("otg vbus=%s id=%s ep0_tx=%u ep0_rx=%u",
                            (devctl & devctl_vbus) == devctl_vbus ? "valid" : "none",
                            (devctl & devctl_bdevice) != 0 ? "b" : "a",
                            1u << (epinfo & 0x0fu), 1u << ((epinfo & 0xf0u) >> 4));

            // Endpoint FIFOs: EP0 is shared, the ACM endpoints have their own
            // halves.  Sizes are powers of two and must fit the 8 KiB window.
            struct fifo_entry {
                u8  ep;
                u8  tx;
                u8  rx;
                u16 size;
            };

            constexpr fifo_entry plan[] = {
                {ep_control, 1, 1, ep0_packet},
                {ep_notify, 1, 0, 64},
                {ep_in, 1, 0, 512},
                {ep_out, 0, 1, 512},
            };

            u32 offset = 0;

            for (const fifo_entry& entry : plan) {
                select_ep(entry.ep);

                // FIFOSZ encodes log2(size) - 3.
                u8  code = 0;
                u32 size = entry.size;

                while (size > 8) {
                    size >>= 1;

                    ++code;
                }

                if (entry.tx != 0) {
                    write8(reg_txfifosz, code);
                    write16(reg_txfifoadd, static_cast<u16>(offset >> 3));
                }

                if (entry.rx != 0) {
                    write8(reg_rxfifosz, code);
                    write16(reg_rxfifoadd, static_cast<u16>(offset >> 3));
                }

                offset += entry.size;
            }

            musb_logs::info("otg fifo bytes=%u", static_cast<unsigned>(offset));

            select_ep(0);
            write8(reg_faddr, 0);
            write8(reg_vendor0, 0); // PIO mode, as U-Boot's glue selects
            write16(reg_intrtxe, 1);
            write16(reg_intrrxe, 0);
            write8(reg_intrusbe, 0xf7);
            write16(reg_txcsr, csr0_flushfifo);
            write16(reg_txcsr, 0);

            if (!dev::usb_acm_init("ttyACM0"))
                musb_logs::info("acm terminal unavailable");
            else
                musb_logs::info("acm terminal ready");

            // Connect: re-assert the pull-up now that the core is ready.
            *at<u32>(musb_base + reg_iscr) |= iscr_dpdm_pullup;

            write8(reg_power, static_cast<u8>(read8(reg_power) | power_softconn));
            wait_pit_ticks(480000u); // 20 ms on

            // Leave DEVCTL alone: the B-device session was started by the
            // host's VBUS and clearing it tears the connection down.

            musb_logs::info("otg connected power=%x iscr=%x devctl=%x",
                            static_cast<unsigned>(read8(reg_power)),
                            static_cast<unsigned>(*at<u32>(musb_base + reg_iscr)),
                            static_cast<unsigned>(read8(reg_devctl)));

            return true;
        }

        void gadget::stop() {
            u8 power = read8(reg_power);

            power &= ~power_softconn;

            write8(reg_power, power);
        }

        void gadget::handle_reset() {
            write8(reg_faddr, 0);

            _address        = 0;
            _configured     = false;
            _out_expected   = 0;
            _notify_pending = false;
            _timeout_logs   = 0;

            select_ep(0);

            // Do not flush EP0 here: the bus reset and the first SETUP can
            // arrive together, and the SETUP already sitting in the FIFO is
            // the host's enumeration request - flushing it leaves the host
            // retrying a descriptor read until it times out.  The hardware
            // has already reset the control endpoint's state.

            for (u32 ep = 1; ep <= 3; ++ep) {
                select_ep(ep);
                write16(reg_txcsr, txcsr_flushfifo | txcsr_clrdatatog);
                write16(reg_txcsr, 0);
                write16(reg_rxcsr, rxcsr_flushfifo | rxcsr_clrdatatog);
                write16(reg_rxcsr, 0);
            }

            select_ep(0);
            write16(reg_intrtxe, 1);
            write16(reg_intrrxe, 0);
            write8(reg_intrusbe, 0xf7);
        }

        void gadget::service() {
            // Bounded drain: a source that stays asserted after its status is
            // acked would otherwise storm the CPU from interrupt context.
            for (u32 round = 0; round < 8; ++round) {
                const u8  intrusb = read8(reg_intrusb);
                const u16 intrtx  = read16(reg_intrtx);
                const u16 intrrx  = read16(reg_intrrx);

                if (intrusb == 0 && intrtx == 0 && intrrx == 0)
                    return;

                if (intrusb != 0)
                    write8(reg_intrusb, intrusb);

                if (intrtx != 0)
                    write16(reg_intrtx, intrtx);

                if (intrrx != 0)
                    write16(reg_intrrx, intrrx);

                if ((intrusb & intr_reset) != 0)
                    handle_reset();

                if ((intrtx & 1u) != 0)
                    ep0_service();

                if (!_configured)
                    continue;

                if ((intrtx & (1u << ep_notify)) != 0)
                    service_notify();

                if ((intrtx & (1u << ep_in)) != 0)
                    service_tx();

                if ((intrrx & (1u << ep_out)) != 0)
                    service_rx();

                service_notify();
                service_tx();
            }
        }

        void gadget::ep0_service() {
            select_ep(0);

            u16 csr = read16(reg_txcsr);

            if ((csr & csr0_sentstall) != 0) {
                write16(reg_txcsr, static_cast<u16>(csr & ~csr0_sentstall));

                _out_expected = 0;

                return;
            }

            if ((csr & csr0_setupend) != 0) {
                // A new SETUP aborted the previous transfer.
                write16(reg_txcsr, csr0_svdsetupend);

                _out_expected = 0;
                csr           = read16(reg_txcsr);
            }

            if ((csr & csr0_rxpktrdy) == 0)
                return;

            if (_out_expected != 0) {
                ep0_out_data();

                return;
            }

            setup_packet setup{};

            auto* raw = reinterpret_cast<u8*>(&setup);

            for (u32 i = 0; i < sizeof setup; ++i) {
                raw[i] = fifo_read(ep_control);
            }

            handle_setup(setup);
        }

        /// Wait (bounded) until the core dropped RXPKTRDY after a SETUP ack.
        void gadget::ep0_wait_rx_clear() {
            for (u32 spin = 0; spin < 100000; ++spin) {
                if ((read16(reg_txcsr) & csr0_rxpktrdy) == 0)
                    return;
            }

            if (_timeout_logs < 4) {
                ++_timeout_logs;

                musb_logs::info("otg ep0 rx timeout csr=%x",
                                static_cast<unsigned>(read16(reg_txcsr)));
            }
        }

        /// Wait (bounded) until the core sent the packet just queued.
        void gadget::ep0_wait_tx_clear() {
            for (u32 spin = 0; spin < 200000; ++spin) {
                if ((read16(reg_txcsr) & csr0_txpktrdy) == 0)
                    return;
            }

            if (_timeout_logs < 4) {
                ++_timeout_logs;

                musb_logs::info("otg ep0 tx timeout csr=%x",
                                static_cast<unsigned>(read16(reg_txcsr)));
            }
        }

        /// Control-IN: send the reply now, one packet at a time, and only
        /// return once the host has taken every byte.
        void gadget::ep0_send(const u8* data, u32 length) {
            select_ep(0);
            write16(reg_txcsr, csr0_svdrxpktrdy);
            ep0_wait_rx_clear();

            u32 remaining = length;

            // A short reply that ends on a full packet needs a terminating
            // zero-length packet unless it already fills the host's request.
            bool zero_packet =
                length != 0 && length % ep0_packet == 0 && length < _control_length;

            while (true) {
                const u32 chunk = remaining > ep0_packet ? ep0_packet : remaining;

                for (u32 i = 0; i < chunk; ++i) {
                    fifo_write(ep_control, data[i]);
                }

                data += chunk;
                remaining -= chunk;

                const bool final = remaining == 0 && !zero_packet;

                write16(reg_txcsr,
                        static_cast<u16>(csr0_txpktrdy | (final ? csr0_dataend : 0u)));
                ep0_wait_tx_clear();

                if (remaining == 0) {
                    if (zero_packet) {
                        zero_packet = false;

                        continue;
                    }

                    return;
                }
            }
        }

        /// Status stage of a request without a data stage: once DATAEND is
        /// set the core sends the zero-length packet itself.
        void gadget::ep0_status() {
            select_ep(0);
            write16(reg_txcsr, csr0_svdrxpktrdy | csr0_dataend);
        }

        void gadget::ep0_out_data() {
            select_ep(0);

            const u16 count = read16(reg_rxcount);

            for (u32 i = 0; i < count; ++i) {
                const u8 byte = fifo_read(ep_control);

                if (i < _out_expected && i < sizeof _out_buffer)
                    _out_buffer[i] = byte;
            }

            _out_expected = _out_expected > count ? _out_expected - count : 0;

            u16 csr = csr0_svdrxpktrdy;

            if (_out_expected == 0 || count < ep0_packet)
                csr |= csr0_dataend;

            write16(reg_txcsr, csr);
        }

        void gadget::ep0_stall() {
            select_ep(0);
            write16(reg_txcsr, csr0_sendstall);

            _out_expected = 0;
        }

        void gadget::handle_setup(const setup_packet& setup) {
            _control_length = setup.length;

            const bool standard = (setup.type & 0x60) == 0;

            if (standard && setup.request == request_set_address) {
                // The address applies after the status stage.  Ack, wait for
                // the core to send the status packet, then program FADDR.
                ep0_status();

                for (u32 spin = 0; spin < 200000; ++spin) {
                    if ((read16(reg_intrtx) & 1u) != 0) {
                        write16(reg_intrtx, 1);
                        break;
                    }
                }

                _address = static_cast<u8>(setup.value & 0x7f);

                write8(reg_faddr, _address);

                return;
            }

            if (standard && setup.request == request_get_descriptor) {
                const u8 type = static_cast<u8>(setup.value >> 8);

                const u8* data = nullptr;

                u32 size = 0;

                switch (type) {
                case descriptor_device:
                    data = device_descriptor;
                    size = sizeof device_descriptor;

                    break;
                case descriptor_config:
                    data = config_descriptor;
                    size = sizeof config_descriptor;

                    break;
                case descriptor_string:
                    if ((setup.value & 0xff) == 0) {
                        data = language_descriptor;
                        size = sizeof language_descriptor;
                    }

                    break;
                case descriptor_qualifier:
                    data = qualifier_descriptor;
                    size = sizeof qualifier_descriptor;

                    break;
                default:
                    break;
                }

                if (data == nullptr)
                    ep0_stall();
                else
                    ep0_send(data, setup.length < size ? setup.length : size);

                return;
            }

            if (standard && setup.request == request_get_status) {
                constexpr u8 zero_status[2]{};

                ep0_send(zero_status, setup.length < 2 ? setup.length : 2);

                return;
            }

            if (standard && setup.request == request_get_configuration) {
                const u8 value = _configured ? 1 : 0;

                ep0_send(&value, 1);

                return;
            }

            if (standard && setup.request == request_get_interface) {
                constexpr u8 alternate = 0;

                ep0_send(&alternate, 1);

                return;
            }

            if (standard && setup.request == request_set_configuration) {
                ep0_status();

                if (setup.value == 0)
                    deconfigure_endpoints();
                else if (setup.value == 1)
                    configure_endpoints();

                return;
            }

            if (standard && (setup.request == request_set_interface ||
                             setup.request == request_clear_feature ||
                             setup.request == request_set_feature)) {
                ep0_status();

                return;
            }

            if (!standard && setup.request == acm_set_line_coding) {
                // The data stage follows the SETUP; release the endpoint and
                // let the OUT packet arrive.
                _out_expected = setup.length < ep0_packet ? setup.length : ep0_packet;

                select_ep(0);
                write16(reg_txcsr, csr0_svdrxpktrdy);

                return;
            }

            if (!standard && setup.request == acm_get_line_coding) {
                ep0_send(line_coding, sizeof line_coding);

                return;
            }

            if (!standard && setup.request == acm_set_control_line) {
                ep0_status();

                return;
            }

            ep0_stall();
        }

        void gadget::configure_endpoints() {
            if (_configured)
                return;

            // notification IN (interrupt)
            select_ep(ep_notify);
            write16(reg_txmaxp, notify_packet);
            write8(reg_txtype, static_cast<u8>((type_interrupt << 4) | ep_notify));
            write8(reg_txinterval, notify_interval);
            write16(reg_txcsr, txcsr_mode | txcsr_clrdatatog);
            write16(reg_txcsr, txcsr_mode | txcsr_clrdatatog);

            // data IN (bulk)
            select_ep(ep_in);
            write16(reg_txmaxp, data_packet);
            write8(reg_txtype, static_cast<u8>((type_bulk << 4) | ep_in));
            write16(reg_txcsr, txcsr_mode | txcsr_clrdatatog);
            write16(reg_txcsr, txcsr_mode | txcsr_clrdatatog);

            // data OUT (bulk)
            select_ep(ep_out);
            write16(reg_rxmaxp, data_packet);
            write8(reg_rxtype, static_cast<u8>((type_bulk << 4) | ep_out));
            write16(reg_rxcsr, rxcsr_flushfifo | rxcsr_clrdatatog);
            write16(reg_rxcsr, rxcsr_flushfifo | rxcsr_clrdatatog);

            write16(reg_intrtxe, static_cast<u16>(1 | (1u << ep_notify) | (1u << ep_in)));
            write16(reg_intrrxe, static_cast<u16>(1u << ep_out));

            select_ep(0);

            _configured     = true;
            _notify_pending = false;
        }

        void gadget::deconfigure_endpoints() {
            _configured = false;

            write16(reg_intrtxe, 1);
            write16(reg_intrrxe, 0);
        }

        void gadget::service_notify() {
            if (!_notify_pending)
                return;

            select_ep(ep_notify);

            if ((read16(reg_txcsr) & txcsr_txpktrdy) != 0)
                return;

            for (u32 i = 0; i < sizeof serial_state_notification; ++i) {
                fifo_write(ep_notify, serial_state_notification[i]);
            }

            write16(reg_txcsr, txcsr_txpktrdy);

            _notify_pending = false;
        }

        void gadget::service_tx() {
            select_ep(ep_in);

            u16 csr = read16(reg_txcsr);

            if ((csr & txcsr_txpktrdy) != 0) {
                _tx_in_flight = true;

                return;
            }

            if (_tx_in_flight) {
                _tx_in_flight = false;

                dev::usb_acm_output_done();
            }

            u8 packet[data_packet]{};

            const u32 count = dev::usb_acm_output(packet, sizeof packet);

            if (count == 0)
                return;

            for (u32 i = 0; i < count; ++i) {
                fifo_write(ep_in, packet[i]);
            }

            csr &= ~txcsr_underrun;
            csr |= txcsr_txpktrdy;

            write16(reg_txcsr, csr);

            _tx_in_flight = true;
        }

        void gadget::service_rx() {
            select_ep(ep_out);

            u16 csr = read16(reg_rxcsr);

            if ((csr & rxcsr_rxpktrdy) == 0)
                return;

            const u16 count = read16(reg_rxcount);

            if (dev::usb_acm_input_space() < count)
                return; // leave the packet in the FIFO; the host retries

            u8 packet[data_packet]{};

            for (u16 i = 0; i < count && i < sizeof packet; ++i) {
                packet[i] = fifo_read(ep_out);
            }

            (void) dev::usb_acm_input(packet, count);

            csr |= rxcsr_wzc;
            csr &= ~rxcsr_rxpktrdy;

            write16(reg_rxcsr, csr);
        }

        void gadget::pump() {
            if (!_configured)
                return;

            service_rx();
            service_tx();
        }

        gadget g_gadget;

        // Serialises controller access between the OTG interrupt and the tty
        // wake hook, which runs in task context from tty_flush_output() and
        // from a read that frees input space.  Both callers use the
        // interrupt-safe guard: in the IRQ path it observes that interrupts
        // are already masked and leaves them masked.
#if defined(ASTIA_MUSB_HOST_TEST)
        void acm_wake(void*) {
            g_gadget.pump();
        }
#else
        astia::core::spinlock g_lock;

        void acm_wake(void*) {
            astia::arch::interrupt_spinlock_guard guard(g_lock);

            g_gadget.pump();
        }
#endif

        // Only the sun4i platform provides the OTG interrupt hook the entry
        // below is attached to, so other builds must not carry it.
#if defined(ASTIA_USB_MUSB_SUN4I)
#if defined(ASTIA_MUSB_HOST_TEST)
        void musb_irq_entry() {
            g_gadget.service();
        }
#else
        void musb_irq_entry() {
            astia::arch::interrupt_spinlock_guard guard(g_lock);

            g_gadget.service();
        }
#endif
#endif
    } // namespace

    bool start() {
        if (!g_gadget.start())
            return false;

            // The OTG interrupt line is the controller's own IRQ: the platform
            // claims it and unmasks it, and every MUSB event runs the service
            // routine in interrupt context.
#if defined(ASTIA_USB_MUSB_SUN4I)
        if (!dev::otg_irq_attach(&musb_irq_entry)) {
            musb_logs::info("otg interrupt unavailable");

            return false;
        }
#else
        // Only the sun4i platform provides the OTG interrupt hook, and the
        // driver is started only there (xhci.cpp guards the call).  Keeping
        // the import out of other builds is what lets usb.km load on ports
        // that have no OTG controller at all.
        return false;
#endif

        // The tty pokes the transport when it queues output or frees input
        // space; without it a packet left in the FIFO on a full ring would
        // never be retried.
        dev::usb_acm_set_wake(&acm_wake, nullptr);

        musb_logs::info("otg interrupt attached");

        return true;
    }

    void service() {
        g_gadget.service();
    }

    void stop() {
        g_gadget.stop();
    }

#if defined(ASTIA_MUSB_HOST_TEST)
    namespace test {
        void reset() {
            g_gadget.test_reset();
        }

        void service() {
            g_gadget.service();
        }

        void pump() {
            g_gadget.pump();
        }

        bool configured() {
            return g_gadget.test_configured();
        }
    } // namespace test
#endif
} // namespace astia::usb::musb
