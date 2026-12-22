#pragma once

#include <stdint.h>

// UHCI 1.1 host controller interface: register map, DMA link structures and
// the field helpers that build them.  The structures below are the wire format
// the controller reads and writes, so their field offsets are part of the
// hardware ABI and are asserted at the bottom.
//
// UHCI is little-endian and addresses 32-bit DMA memory.  The driver only uses
// 32-bit physical addresses; every buffer it programs lives below 4 GiB.
namespace astia::usb::uhci {
    // ---- Host controller registers (offset from the PCI I/O BAR) ----
    constexpr uint16_t reg_command         = 0x00; // USBCMD, 16-bit
    constexpr uint16_t reg_status          = 0x02; // USBSTS, 16-bit
    constexpr uint16_t reg_interrupt       = 0x04; // USBINTR, 16-bit
    constexpr uint16_t reg_frame_number    = 0x06; // FRNUM, 16-bit
    constexpr uint16_t reg_frame_list_base = 0x08; // FLBASEADD, 32-bit
    constexpr uint16_t reg_sof_modify      = 0x0c; // SOFMOD, 8-bit
    constexpr uint16_t reg_port_status     = 0x10; // PORTSC1, 16-bit per port
    constexpr uint16_t port_status_stride  = 2;

    // ---- USBCMD ----
    constexpr uint16_t command_run            = 1u << 0;
    constexpr uint16_t command_reset          = 1u << 1;
    constexpr uint16_t command_global_reset   = 1u << 2;
    constexpr uint16_t command_global_suspend = 1u << 3;
    constexpr uint16_t command_force_resume   = 1u << 4;
    constexpr uint16_t command_debug          = 1u << 5;
    constexpr uint16_t command_configure      = 1u << 6;
    constexpr uint16_t command_max_packet     = 1u << 7;

    // ---- USBSTS ----
    constexpr uint16_t status_interrupt      = 1u << 0;
    constexpr uint16_t status_error          = 1u << 1;
    constexpr uint16_t status_resume         = 1u << 2;
    constexpr uint16_t status_system_error   = 1u << 3;
    constexpr uint16_t status_process_error  = 1u << 4;
    constexpr uint16_t status_halted         = 1u << 5;
    constexpr uint16_t status_write_to_clear = status_interrupt | status_error |
                                               status_resume | status_system_error |
                                               status_process_error;

    // ---- USBINTR ----
    constexpr uint16_t interrupt_timeout      = 1u << 0;
    constexpr uint16_t interrupt_resume       = 1u << 1;
    constexpr uint16_t interrupt_complete     = 1u << 2;
    constexpr uint16_t interrupt_short_packet = 1u << 3;

    // ---- FRNUM / FLBASEADD ----
    constexpr uint16_t frame_number_mask  = 0x7ff;
    constexpr uint32_t frame_list_mask    = 0xfffff000;
    constexpr unsigned frame_list_entries = 1024;

    // ---- PORTSC ----
    constexpr uint16_t port_connected      = 1u << 0;
    constexpr uint16_t port_connect_change = 1u << 1;
    constexpr uint16_t port_enabled        = 1u << 2;
    constexpr uint16_t port_enable_change  = 1u << 3;
    constexpr uint16_t port_line_dplus     = 1u << 4;
    constexpr uint16_t port_line_dminus    = 1u << 5;
    constexpr uint16_t port_resume         = 1u << 6;
    constexpr uint16_t port_reserved       = 1u << 7; // reads as 1, write 0
    constexpr uint16_t port_low_speed      = 1u << 8;
    constexpr uint16_t port_reset          = 1u << 9;
    constexpr uint16_t port_suspend        = 1u << 12;
    constexpr uint16_t port_write_to_clear = port_connect_change | port_enable_change;
    constexpr uint16_t port_write_zero     = 1u << 13 | 1u << 14 | 1u << 15;

    // ---- Link pointers ----
    // A link pointer is a 16-byte-aligned address with control bits below it:
    // bit 0 terminates the schedule, bit 1 says the target is a queue head and
    // bit 2 selects depth-first traversal for a TD chain.
    constexpr uint32_t link_terminate    = 1u;
    constexpr uint32_t link_queue_head   = 1u << 1;
    constexpr uint32_t link_depth_first  = 1u << 2;
    constexpr uint32_t link_address_mask = 0xfffffff0u;

    constexpr uint32_t link_to_queue_head(uint32_t physical) {
        return (physical & link_address_mask) | link_queue_head;
    }

    constexpr uint32_t link_to_transfer_descriptor(uint32_t physical) {
        return physical & link_address_mask;
    }

    // ---- Transfer descriptor token ----
    constexpr uint8_t pid_in    = 0x69;
    constexpr uint8_t pid_out   = 0xe1;
    constexpr uint8_t pid_setup = 0x2d;

    constexpr uint32_t token_pid_mask       = 0xff;
    constexpr unsigned token_address_shift  = 8;
    constexpr uint32_t token_address_mask   = 0x7fu << token_address_shift;
    constexpr unsigned token_endpoint_shift = 15;
    constexpr uint32_t token_endpoint_mask  = 0xfu << token_endpoint_shift;
    constexpr uint32_t token_toggle         = 1u << 19;
    constexpr unsigned token_length_shift   = 21;
    constexpr uint32_t token_length_mask    = 0x7ffu << token_length_shift;

    /// Build a TD token.  Max Length is encoded as n-1 like the actual length,
    /// so a zero-length stage stores 0x7ff and a length above 0x7ff is clamped
    /// by the mask.  The data toggle is explicit for every TD: the controller
    /// does not infer it from the endpoint.
    constexpr uint32_t make_token(uint8_t pid, uint8_t address, uint8_t endpoint,
                                  bool toggle, uint16_t length) {
        return static_cast<uint32_t>(pid) |
               ((static_cast<uint32_t>(address) & 0x7fu) << token_address_shift) |
               ((static_cast<uint32_t>(endpoint) & 0xfu) << token_endpoint_shift) |
               (toggle ? token_toggle : 0u) |
               ((static_cast<uint32_t>(length - 1u) & 0x7ffu) << token_length_shift);
    }

    constexpr uint8_t token_pid(uint32_t token) {
        return static_cast<uint8_t>(token & token_pid_mask);
    }

    constexpr uint16_t token_length(uint32_t token) {
        return static_cast<uint16_t>(
            (((token & token_length_mask) >> token_length_shift) + 1u) & 0x7ffu);
    }

    constexpr bool token_data_toggle(uint32_t token) {
        return (token & token_toggle) != 0;
    }

    // ---- Transfer descriptor status ----
    constexpr uint32_t status_actual_length_mask = 0x7ffu;
    constexpr uint32_t status_bitstuff_error     = 1u << 17;
    constexpr uint32_t status_crc_error          = 1u << 18;
    constexpr uint32_t status_nak                = 1u << 19;
    constexpr uint32_t status_babble             = 1u << 20;
    constexpr uint32_t status_buffer_error       = 1u << 21;
    constexpr uint32_t status_stalled            = 1u << 22;
    constexpr uint32_t status_active             = 1u << 23;
    constexpr uint32_t status_complete           = 1u << 24; // IOC
    constexpr uint32_t status_isochronous        = 1u << 25;
    constexpr uint32_t status_low_speed          = 1u << 26;
    constexpr unsigned status_error_count_shift  = 27;
    constexpr uint32_t status_error_count_mask   = 3u << status_error_count_shift;
    constexpr uint32_t status_short_packet       = 1u << 29;

    constexpr uint32_t status_error_mask = status_bitstuff_error | status_crc_error |
                                           status_babble | status_buffer_error |
                                           status_stalled;

    /// Actual Length is encoded as n-1 as well; the field wraps so an
    /// all-ones value decodes to zero bytes.
    constexpr unsigned actual_length(uint32_t status) {
        return ((status & status_actual_length_mask) + 1u) & status_actual_length_mask;
    }

    constexpr bool td_active(uint32_t status) {
        return (status & status_active) != 0;
    }

    constexpr bool td_failed(uint32_t status) {
        return (status & status_error_mask) != 0;
    }

    /// Software-owned TD status: Active is set, the error counter starts at its
    /// maximum and the controller clears both as it retires the TD.
    constexpr uint32_t make_td_status(bool low_speed, bool interrupt_on_complete = false,
                                      bool     short_packet = false,
                                      unsigned error_count  = 3) {
        return status_active | ((error_count & 0x3u) << status_error_count_shift) |
               (low_speed ? status_low_speed : 0u) |
               (interrupt_on_complete ? status_complete : 0u) |
               (short_packet ? status_short_packet : 0u);
    }

    // ---- DMA link structures ----
    struct queue_head {
        uint32_t link;    // horizontal pointer to the next schedule entry
        uint32_t element; // element pointer into this queue's TD chain
    };

    struct transfer_descriptor {
        uint32_t link;   // next TD, or terminate
        uint32_t status; // retired by the controller; Active owned by software
        uint32_t token;  // PID, address, endpoint, toggle, max length
        uint32_t buffer; // physical data buffer
    };

    static_assert(sizeof(queue_head) == 8, "UHCI queue head is 8 bytes");
    static_assert(sizeof(transfer_descriptor) == 16, "UHCI TD is 16 bytes");

    inline void fill_queue_head(queue_head& entry, uint32_t link, uint32_t element) {
        entry.link    = link;
        entry.element = element;
    }

    inline void fill_transfer_descriptor(transfer_descriptor& entry, uint32_t link,
                                         uint32_t status, uint32_t token,
                                         uint32_t buffer) {
        entry.link   = link;
        entry.status = status;
        entry.token  = token;
        entry.buffer = buffer;
    }

    /// The endpoint's data toggle after `transferred` bytes moved.
    ///
    /// USB 2.0 section 8.6.1: the toggle flips after every successful packet,
    /// short or not - a short packet is still a successful transaction - and a
    /// completed zero-length packet is one packet as well.  The packet count
    /// is the ceiling of the byte count over the packet size, with a minimum
    /// of one for a completed transfer.
    constexpr bool advance_toggle(bool toggle, uint32_t transferred,
                                  uint16_t max_packet) {
        if (max_packet == 0)
            return toggle;

        // Quotient plus remainder instead of (transferred + max_packet - 1):
        // the sum can overflow for a large transfer.
        uint32_t packets = transferred / max_packet;

        // A completed zero-length packet is one packet too.
        if (transferred == 0 || transferred % max_packet != 0)
            ++packets;

        // One flip per packet; an even count lands on the same bit.
        return (packets & 1u) != 0 ? !toggle : toggle;
    }

    /// Consecutive failed interrupt transfers before the endpoint is dropped.
    constexpr unsigned interrupt_failure_limit = 5;

    /// Software side of the persistent interrupt IN TD.  The controller owns
    /// the TD until it retires; this state machine consumes a TD status and
    /// says whether to keep waiting, deliver the report, re-arm the TD after a
    /// failed transfer, or give the endpoint up.
    enum class interrupt_action : uint8_t {
        wait,
        report,
        retry,
        give_up,
    };

    struct interrupt_state {
        bool     toggle      = false;
        unsigned failures    = 0;
        unsigned length      = 0;
        uint32_t last_status = 0;

        /// Feed one TD status.  A NAKed TD stays active; a failed transfer is
        /// retried with the same toggle, because the device never acknowledged
        /// the packet, until `failure_limit` consecutive errors; a retired TD
        /// advances the toggle by the short-packet rule.
        ///
        /// A STALL is different: the endpoint is halted until the host clears
        /// the halt with a control request, which this poll (timer context)
        /// cannot issue.  The endpoint is given up at once, counting the one
        /// real failure, with the toggle back at DATA0 for a later restart
        /// after the halt is cleared.
        interrupt_action step(uint32_t status, uint16_t max_packet, unsigned capacity,
                              unsigned failure_limit = interrupt_failure_limit) {
            if (td_active(status)) {
                length = 0;

                return interrupt_action::wait;
            }

            last_status = status;
            length      = 0;

            if ((status & status_stalled) != 0) {
                toggle = false;

                ++failures;

                return interrupt_action::give_up;
            }

            if (td_failed(status)) {
                ++failures;

                return failures >= failure_limit ? interrupt_action::give_up
                                                 : interrupt_action::retry;
            }

            failures = 0;
            length   = actual_length(status);

            if (length > capacity)
                length = capacity;

            toggle = advance_toggle(toggle, length, max_packet);

            return interrupt_action::report;
        }

        /// A fresh endpoint starts from DATA0 with no error history.
        void reset() {
            toggle      = false;
            failures    = 0;
            length      = 0;
            last_status = 0;
        }
    };

    /// Attempts at terminating a queue's element pointer before giving up.
    constexpr unsigned terminate_attempts = 1000;

    /// What the hotplug scan does with one port after reading its status.
    enum class port_event : uint8_t {
        none,
        detach,
        enumerate,
    };

    /// First action for one port observation.  `recorded` says the port has a
    /// device record (attempted or classified).  A connect change while the
    /// port stays connected is a fast swap: the old record is detached first,
    /// and the next call with `recorded` clear enumerates the new device.
    constexpr port_event port_event_for(bool connected, bool connect_change,
                                        bool recorded) {
        if (!connected)
            return recorded ? port_event::detach : port_event::none;

        if (connect_change && recorded)
            return port_event::detach;

        return recorded ? port_event::none : port_event::enumerate;
    }

    /// One step of the queue de-publish handshake.  The controller retires a
    /// TD before it updates the element pointer, so a late update can
    /// overwrite the termination software just wrote; true means "write the
    /// termination again and keep waiting".
    constexpr bool terminate_retry(uint32_t readback, unsigned attempts,
                                   unsigned limit = terminate_attempts) {
        return readback != link_terminate && attempts < limit;
    }

    // ---- SCSI command blocks ----
    constexpr uint8_t scsi_read10  = 0x28;
    constexpr uint8_t scsi_write10 = 0x2a;

    /// Build a READ(10)/WRITE(10) command block.  LBA and transfer length are
    /// big-endian fields at bytes 2..5 and 7..8.
    inline void make_rw10_command(uint8_t command[10], uint32_t lba, unsigned blocks,
                                  bool write) {
        for (unsigned i = 0; i < 10; ++i) {
            command[i] = 0;
        }

        command[0] = write ? scsi_write10 : scsi_read10;
        command[2] = static_cast<uint8_t>(lba >> 24);
        command[3] = static_cast<uint8_t>(lba >> 16);
        command[4] = static_cast<uint8_t>(lba >> 8);
        command[5] = static_cast<uint8_t>(lba);
        command[7] = static_cast<uint8_t>(blocks >> 8);
        command[8] = static_cast<uint8_t>(blocks);
    }

    /// Register the UHCI PCI driver with the kernel driver registry.  Returns
    /// 0 when the driver was registered or the port has no UHCI support, and a
    /// negative errno otherwise.
    int register_driver();
} // namespace astia::usb::uhci
