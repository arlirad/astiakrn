#pragma once

#include <stdint.h>

// EHCI 1.0 host controller interface: register map, DMA link structures and
// the field helpers that build them.  The structures below are the wire
// format the controller reads and writes, so their field offsets are part of
// the hardware ABI and are asserted at the bottom.
//
// The driver only enables 32-bit DMA addresses; the 64-bit buffer pointer
// fields are kept (and always written as zero) so a controller that reports
// 64-bit addressing still reads a well-formed structure.
namespace astia::usb::ehci {
    // ---- Capability registers (offset from the MMIO base) ----
    constexpr unsigned cap_caplength  = 0x00; // u8, size of this register set
    constexpr unsigned cap_hciversion = 0x02; // u16
    constexpr unsigned cap_hcsparams  = 0x04; // u32
    constexpr unsigned cap_hccparams  = 0x08; // u32
    constexpr unsigned cap_portroute  = 0x0c; // u32

    // HCSPARAMS fields.
    constexpr unsigned hcs_nports_shift = 0;
    constexpr unsigned hcs_nports_mask  = 0x0fu;
    constexpr unsigned hcs_ppc          = 1u << 4; // port power control
    constexpr unsigned hcs_n_cc_shift   = 12;
    constexpr unsigned hcs_n_cc_mask    = 0x0fu;
    constexpr unsigned hcs_n_pcc_shift  = 8;
    constexpr unsigned hcs_n_pcc_mask   = 0x0fu;

    // HCCPARAMS fields.
    constexpr unsigned hcc_address_64bit = 1u << 0;
    constexpr unsigned hcc_async_park    = 1u << 2;

    // ---- Operational registers (offset from the operational base) ----
    constexpr unsigned op_usbcmd           = 0x00;
    constexpr unsigned op_usbsts           = 0x04;
    constexpr unsigned op_usbintr          = 0x08;
    constexpr unsigned op_frindex          = 0x0c;
    constexpr unsigned op_ctrldssegment    = 0x10;
    constexpr unsigned op_periodiclistbase = 0x14;
    constexpr unsigned op_asynclistaddr    = 0x18;
    constexpr unsigned op_configflag       = 0x40;
    constexpr unsigned op_portsc           = 0x44; // one per port, 4 bytes apart

    // USBCMD bits.
    constexpr uint32_t cmd_run             = 1u << 0;
    constexpr uint32_t cmd_hcreset         = 1u << 1;
    constexpr uint32_t cmd_frame_size_1024 = 1u << 2;
    constexpr uint32_t cmd_periodic_enable = 1u << 4;
    constexpr uint32_t cmd_async_enable    = 1u << 5;
    constexpr uint32_t cmd_async_advance   = 1u << 6;
    constexpr unsigned cmd_itc_shift       = 16;

    // USBSTS bits.
    constexpr uint32_t sts_usb_interrupt   = 1u << 0;
    constexpr uint32_t sts_usb_error       = 1u << 1;
    constexpr uint32_t sts_port_change     = 1u << 2;
    constexpr uint32_t sts_frame_rollover  = 1u << 3;
    constexpr uint32_t sts_host_error      = 1u << 4;
    constexpr uint32_t sts_async_advance   = 1u << 5;
    constexpr uint32_t sts_halted          = 1u << 12;
    constexpr uint32_t sts_reclamation     = 1u << 13;
    constexpr uint32_t sts_periodic_status = 1u << 14;
    constexpr uint32_t sts_async_status    = 1u << 15;
    constexpr uint32_t sts_error_bits      = sts_usb_error | sts_host_error;

    // PORTSC bits.  The change bits are write-one-to-clear; the RW bits below
    // are only written back with the change bits cleared, never with an
    // unrelated value.
    constexpr uint32_t port_connected       = 1u << 0;
    constexpr uint32_t port_connect_change  = 1u << 1;
    constexpr uint32_t port_enabled         = 1u << 2;
    constexpr uint32_t port_enable_change   = 1u << 3;
    constexpr uint32_t port_overcurrent     = 1u << 4;
    constexpr uint32_t port_overcurrent_chg = 1u << 5;
    constexpr uint32_t port_resume          = 1u << 6;
    constexpr uint32_t port_suspend         = 1u << 7;
    constexpr uint32_t port_reset           = 1u << 8;
    constexpr uint32_t port_power           = 1u << 12;
    constexpr uint32_t port_owner           = 1u << 13;
    constexpr unsigned port_speed_shift     = 22;
    constexpr unsigned port_speed_mask      = 0x3u;
    constexpr uint32_t port_change_bits =
        port_connect_change | port_enable_change | port_overcurrent_chg;

    // PORTSC speed encoding.
    constexpr uint8_t speed_full = 0;
    constexpr uint8_t speed_low  = 1;
    constexpr uint8_t speed_high = 2;

    // ---- Port ownership (EHCI <-> companion) ----
    // A root port with a companion controller is owned by EHCI while POWNER
    // is clear and by the companion while it is set.  EHCI may only drive a
    // port it owns; a device that does not come up high speed must be handed
    // back, and a handoff only counts when the POWNER read-back confirms it.
    enum class port_action : uint8_t {
        none,
        reset,
        hand_off,
    };

    struct port_ownership {
        bool connected      = false; // PORTSC.CCS
        bool companion      = false; // PORTSC.POWNER
        bool enabled        = false; // PORTSC.PED after a reset
        bool reset_done     = false;
        bool handoff_failed = false;

        /// Samples the port.  A disconnect forgets the attempt history, so a
        /// later reconnect starts a fresh handoff.
        void observe(bool port_connected, bool companion_owned) {
            if (!port_connected) {
                reset_done     = false;
                enabled        = false;
                handoff_failed = false;
            }

            connected = port_connected;
            companion = companion_owned;
        }

        /// The next action: nothing for an empty or companion-owned port, a
        /// reset for an owned connected port, and a handoff once the reset did
        /// not enable it.
        port_action step() const {
            if (!connected || companion || handoff_failed)
                return port_action::none;

            if (enabled)
                return port_action::none; // ready to enumerate

            return reset_done ? port_action::hand_off : port_action::reset;
        }

        void reset_finished(bool port_enabled) {
            reset_done = true;
            enabled    = port_enabled;
        }

        /// Records the POWNER read-back after the handoff write.
        void handoff_finished(bool companion_owned) {
            reset_done     = false;
            enabled        = false;
            companion      = companion_owned;
            handoff_failed = !companion_owned;
        }
    };

    // qTD token bits.
    constexpr uint32_t qtd_active            = 1u << 7;
    constexpr uint32_t qtd_halted            = 1u << 6;
    constexpr uint32_t qtd_data_error        = 1u << 5;
    constexpr uint32_t qtd_babble            = 1u << 4;
    constexpr uint32_t qtd_transaction_error = 1u << 3;
    constexpr uint32_t qtd_missed_microframe = 1u << 2;
    constexpr uint32_t qtd_split_state       = 1u << 1;
    constexpr uint32_t qtd_ping_state        = 1u << 0;
    constexpr uint32_t qtd_status_mask       = 0x7fu;
    constexpr uint32_t qtd_error_mask        = qtd_halted | qtd_data_error | qtd_babble |
                                        qtd_transaction_error | qtd_missed_microframe;
    constexpr unsigned qtd_bytes_shift = 16;
    constexpr uint32_t qtd_bytes_mask  = 0x7fffu;
    constexpr unsigned qtd_cerr_shift  = 10;
    constexpr unsigned qtd_pid_shift   = 8;
    constexpr uint32_t qtd_pid_mask    = 0x3u;
    constexpr uint32_t qtd_ioc         = 1u << 15;
    constexpr uint32_t qtd_toggle      = 1u << 31;

    // PID encoding in the qTD token.
    constexpr uint8_t pid_out   = 0;
    constexpr uint8_t pid_in    = 1;
    constexpr uint8_t pid_setup = 2;

    // Standard next-link pointer: bit 0 terminates the list, and bits 1:0
    // select the target type (01 = queue head).
    constexpr uint32_t link_terminate = 1u;
    constexpr uint32_t link_type_qh   = 2u;

    struct alignas(32) qtd {
        uint32_t next;
        uint32_t alt_next;
        uint32_t token;
        uint32_t buffer[5];
        uint32_t buffer_hi[5];
    };

    struct alignas(32) qh {
        uint32_t horizontal;
        uint32_t characteristics;
        uint32_t capabilities;
        uint32_t current_qtd;
        // Overlay: mirrored by the controller while a transfer is running.
        uint32_t next_qtd;
        uint32_t alt_next_qtd;
        uint32_t token;
        uint32_t buffer[5];
        uint32_t buffer_hi[5];
    };

    static_assert(sizeof(qtd) == 64, "qTD slot keeps the 32-byte alignment");
    static_assert(sizeof(qh) == 96, "qH slot keeps the 32-byte alignment");
    static_assert(__builtin_offsetof(qtd, token) == 8, "qTD token offset");
    static_assert(__builtin_offsetof(qtd, buffer) == 12, "qTD buffer offset");
    static_assert(__builtin_offsetof(qtd, buffer_hi) == 32, "qTD high buffer offset");
    static_assert(__builtin_offsetof(qh, current_qtd) == 12, "qH current qTD offset");
    static_assert(__builtin_offsetof(qh, next_qtd) == 16, "qH overlay next offset");
    static_assert(__builtin_offsetof(qh, token) == 24, "qH overlay token offset");
    static_assert(__builtin_offsetof(qh, buffer) == 28, "qH overlay buffer offset");
    static_assert(__builtin_offsetof(qh, buffer_hi) == 48,
                  "qH overlay high buffer offset");

    /// Build a qTD token.  The active bit is set: the controller clears it
    /// when it finishes the transfer and leaves the completion status behind.
    constexpr uint32_t make_token(uint8_t pid, uint32_t bytes, bool toggle,
                                  bool     interrupt_on_complete = true,
                                  unsigned error_counter         = 3) {
        return (toggle ? qtd_toggle : 0u) |
               ((bytes & qtd_bytes_mask) << qtd_bytes_shift) |
               (interrupt_on_complete ? qtd_ioc : 0u) |
               ((error_counter & 0x3u) << qtd_cerr_shift) |
               ((static_cast<uint32_t>(pid) & qtd_pid_mask) << qtd_pid_shift) |
               qtd_active;
    }

    constexpr bool token_active(uint32_t token) {
        return (token & qtd_active) != 0;
    }

    constexpr bool token_failed(uint32_t token) {
        return (token & qtd_error_mask) != 0;
    }

    constexpr uint32_t token_remaining(uint32_t token) {
        return (token >> qtd_bytes_shift) & qtd_bytes_mask;
    }

    constexpr uint8_t token_pid(uint32_t token) {
        return static_cast<uint8_t>((token >> qtd_pid_shift) & qtd_pid_mask);
    }

    /// The endpoint's data toggle after `transferred` bytes moved.
    ///
    /// USB 2.0 §5.8.5: the toggle is a persistent per-endpoint sequence.
    /// Every successfully acknowledged packet advances it, a zero-length
    /// packet included, and a short packet ends the transfer without
    /// re-seeding it (R1's cross-driver findings on #1170, #1173 and #1176).
    constexpr bool advance_toggle(bool toggle, uint32_t transferred,
                                  uint16_t max_packet) {
        if (max_packet == 0)
            return toggle;

        // A zero-length packet is still one packet.  Otherwise round up,
        // written so that transferred + max_packet - 1 cannot overflow.
        const uint32_t packets =
            transferred == 0 ? 1u : (transferred - 1u) / max_packet + 1u;

        return (packets & 1u) != 0 ? !toggle : toggle;
    }

    /// Fill one qTD for a buffer that must stay inside a single 4 KiB page
    /// (the page selector stays 0, so the first buffer pointer carries the
    /// complete address including its page offset).
    inline void fill_qtd(qtd& entry, uint32_t next, uint32_t alt_next, uint32_t token,
                         uint32_t buffer) {
        entry.next      = next;
        entry.alt_next  = alt_next;
        entry.token     = token;
        entry.buffer[0] = buffer;

        for (unsigned i = 1; i < 5; ++i) {
            entry.buffer[i] = 0;
        }

        for (unsigned i = 0; i < 5; ++i) {
            entry.buffer_hi[i] = 0;
        }
    }

    // QH endpoint characteristics fields (dword 1).
    constexpr unsigned qh_nak_reload_shift = 28;
    constexpr uint32_t qh_nak_reload       = 8u;
    // High-bandwidth pipe multiplier (dword 2, bits 31:30).  The A10 never
    // completes a transaction - not even the SETUP stage to the root hub -
    // when this field is zero, although EHCI says it only applies to
    // high-bandwidth interrupt/isochronous endpoints.  U-Boot programs 1 for
    // every queue head and its transfers work, so mirror that.
    constexpr uint32_t qh_multiplier       = 1u << 30;
    constexpr unsigned qh_max_packet_shift = 16;
    constexpr uint32_t qh_control_endpoint = 1u << 27;
    constexpr uint32_t qh_head_reclaim     = 1u << 15;
    constexpr uint32_t qh_dtc              = 1u << 14;
    constexpr unsigned qh_speed_shift      = 12;
    constexpr unsigned qh_endpoint_shift   = 8;
    constexpr uint32_t qh_address_mask     = 0x7fu;

    /// Program a queue head for one endpoint.  `control` selects the control
    /// endpoint flag; `head` marks the head of the asynchronous reclamation
    /// list (exactly one queue head of the list must set it).
    inline void configure_qh(qh& entry, uint8_t address, uint8_t endpoint,
                             uint16_t max_packet, uint8_t speed, bool control,
                             bool head) {
        entry.characteristics =
            (qh_nak_reload << qh_nak_reload_shift) |
            ((static_cast<uint32_t>(max_packet) << qh_max_packet_shift) & 0x07ff0000u) |
            (control ? qh_control_endpoint : 0u) | (head ? qh_head_reclaim : 0u) |
            qh_dtc | (static_cast<uint32_t>(speed & 0x3u) << qh_speed_shift) |
            ((static_cast<uint32_t>(endpoint) & 0x0fu) << qh_endpoint_shift) |
            (static_cast<uint32_t>(address) & qh_address_mask);
        entry.capabilities = qh_multiplier;
    }

    /// Queue-head dword 2 for an interrupt endpoint.  The multiplier must
    /// survive (see qh_multiplier), while the S-mask selects a microframe for
    /// full/low speed; high speed leaves it clear because the frame list
    /// encodes the poll rate.
    constexpr uint32_t interrupt_capabilities(uint8_t speed) {
        return qh_multiplier | (speed == speed_high ? 0u : 1u);
    }

    /// Put the queue head back into its idle state: no current transfer and no
    /// stale completion status in the overlay.
    inline void idle_qh(qh& entry) {
        entry.current_qtd  = link_terminate;
        entry.next_qtd     = link_terminate;
        entry.alt_next_qtd = link_terminate;
        entry.token        = 0;

        for (unsigned i = 0; i < 5; ++i) {
            entry.buffer[i]    = 0;
            entry.buffer_hi[i] = 0;
        }
    }

    /// Arm the queue head with the first qTD of a chain.  The overlay must
    /// have been idled first (or hold a completed transfer).
    inline void submit_qh(qh& entry, uint32_t first_qtd) {
        entry.next_qtd = first_qtd;
    }

    /// Register the EHCI platform driver.  The platform bus (device tree or the
    /// port's board table) publishes the controllers and the driver registry
    /// binds them; returns 0 or the registration error.
    int register_platform_driver();

    /// Register the PCI EHCI driver, whose root ports are routed between the
    /// controller and the UHCI/OHCI companions.  Returns 0 or the
    /// registration error.
    int register_pci_driver();
} // namespace astia::usb::ehci
