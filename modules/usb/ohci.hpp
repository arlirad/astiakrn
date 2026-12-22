#pragma once

#include "usb_toggle.hpp"

#include <stdint.h>

// OHCI 1.0 host controller interface: register map, DMA link structures and
// the field helpers that build them.  The structures below are the wire format
// the controller reads and writes, so their field offsets are part of the
// hardware ABI and are asserted at the bottom.
//
// OHCI is little-endian and addresses 32-bit DMA memory.  The driver only uses
// 32-bit physical addresses; every buffer it programs lives below 4 GiB.
namespace astia::usb::ohci {
    // ---- Host controller registers (offset from the MMIO base) ----
    constexpr unsigned hc_revision           = 0x00;
    constexpr unsigned hc_control            = 0x04;
    constexpr unsigned hc_command_status     = 0x08;
    constexpr unsigned hc_interrupt_status   = 0x0c;
    constexpr unsigned hc_interrupt_enable   = 0x10;
    constexpr unsigned hc_interrupt_disable  = 0x14;
    constexpr unsigned hc_hcca               = 0x18;
    constexpr unsigned hc_period_current_ed  = 0x1c;
    constexpr unsigned hc_control_head_ed    = 0x20;
    constexpr unsigned hc_control_current_ed = 0x24;
    constexpr unsigned hc_bulk_head_ed       = 0x28;
    constexpr unsigned hc_bulk_current_ed    = 0x2c;
    constexpr unsigned hc_done_head          = 0x30;
    constexpr unsigned hc_fm_interval        = 0x34;
    constexpr unsigned hc_fm_remaining       = 0x38;
    constexpr unsigned hc_fm_number          = 0x3c;
    constexpr unsigned hc_periodic_start     = 0x40;
    constexpr unsigned hc_ls_threshold       = 0x44;
    constexpr unsigned hc_rh_descriptor_a    = 0x48;
    constexpr unsigned hc_rh_descriptor_b    = 0x4c;
    constexpr unsigned hc_rh_status          = 0x50;
    constexpr unsigned hc_rh_port_status     = 0x54; // one per port, 4 bytes apart

    // ---- HcControl ----
    constexpr uint32_t control_cbsr_mask        = 0x3u;
    constexpr uint32_t control_ple              = 1u << 2;
    constexpr uint32_t control_ie               = 1u << 3;
    constexpr uint32_t control_cle              = 1u << 4;
    constexpr uint32_t control_ble              = 1u << 5;
    constexpr uint32_t control_hcfs_mask        = 0x3u << 6;
    constexpr uint32_t control_hcfs_reset       = 0u << 6;
    constexpr uint32_t control_hcfs_resume      = 1u << 6;
    constexpr uint32_t control_hcfs_operational = 2u << 6;
    constexpr uint32_t control_hcfs_suspend     = 3u << 6;
    constexpr uint32_t control_ir               = 1u << 8;
    constexpr uint32_t control_rwc              = 1u << 9;
    constexpr uint32_t control_rwe              = 1u << 10;

    // ---- HcCommandStatus ----
    constexpr uint32_t command_hcr = 1u << 0; // host controller reset
    constexpr uint32_t command_clf = 1u << 1; // control list filled
    constexpr uint32_t command_blf = 1u << 2; // bulk list filled
    constexpr uint32_t command_ocr = 1u << 3; // ownership change request
    constexpr uint32_t command_soc = 0x3u << 16;

    // ---- HcInterruptStatus / HcInterruptEnable / HcInterruptDisable ----
    constexpr uint32_t interrupt_so   = 1u << 0;  // scheduling overrun
    constexpr uint32_t interrupt_wd   = 1u << 1;  // HcDoneHead writeback
    constexpr uint32_t interrupt_sf   = 1u << 2;  // start of frame
    constexpr uint32_t interrupt_rd   = 1u << 3;  // resume detect
    constexpr uint32_t interrupt_ue   = 1u << 4;  // unrecoverable error
    constexpr uint32_t interrupt_fno  = 1u << 5;  // frame number overflow
    constexpr uint32_t interrupt_rhsc = 1u << 6;  // root hub status change
    constexpr uint32_t interrupt_oc   = 1u << 30; // ownership change
    constexpr uint32_t interrupt_mie  = 1u << 31; // master interrupt enable

    // ---- HcFmInterval ----
    constexpr uint32_t fm_interval_fi_mask     = 0x00003fffu;
    constexpr unsigned fm_interval_fsmps_shift = 16;
    constexpr uint32_t fm_interval_fsmps_mask  = 0x7fff0000u;
    constexpr uint32_t fm_interval_fit         = 1u << 31;

    // ---- HcRhDescriptorA ----
    constexpr uint32_t rh_a_ndp_mask     = 0xffu;
    constexpr uint32_t rh_a_psm          = 1u << 8;
    constexpr uint32_t rh_a_nps          = 1u << 9;
    constexpr uint32_t rh_a_dt           = 1u << 10;
    constexpr uint32_t rh_a_ocpm         = 1u << 11;
    constexpr uint32_t rh_a_nocp         = 1u << 12;
    constexpr unsigned rh_a_potpgt_shift = 24;
    constexpr uint32_t rh_a_potpgt_mask  = 0xffu << 24;

    // ---- HcRhStatus ----
    constexpr uint32_t rh_status_lps  = 1u << 0;
    constexpr uint32_t rh_status_oci  = 1u << 1;
    constexpr uint32_t rh_status_drwe = 1u << 15;
    constexpr uint32_t rh_status_lpsc = 1u << 16;
    constexpr uint32_t rh_status_ocic = 1u << 17;
    constexpr uint32_t rh_status_crwe = 1u << 31;

    // ---- HcRhPortStatus ----
    constexpr uint32_t rh_port_ccs  = 1u << 0;
    constexpr uint32_t rh_port_pes  = 1u << 1;
    constexpr uint32_t rh_port_pss  = 1u << 2;
    constexpr uint32_t rh_port_poci = 1u << 3;
    constexpr uint32_t rh_port_prs  = 1u << 4;
    constexpr uint32_t rh_port_pps  = 1u << 8;
    constexpr uint32_t rh_port_lsda = 1u << 9;
    constexpr uint32_t rh_port_csc  = 1u << 16;
    constexpr uint32_t rh_port_pesc = 1u << 17;
    constexpr uint32_t rh_port_pssc = 1u << 18;
    constexpr uint32_t rh_port_ocic = 1u << 19;
    constexpr uint32_t rh_port_prsc = 1u << 20;
    constexpr uint32_t rh_port_write_to_clear =
        rh_port_csc | rh_port_pesc | rh_port_pssc | rh_port_ocic | rh_port_prsc;

    // ---- Endpoint descriptor ----
    constexpr uint32_t ed_address_mask     = 0x7fu;
    constexpr unsigned ed_endpoint_shift   = 7;
    constexpr uint32_t ed_endpoint_mask    = 0xfu << ed_endpoint_shift;
    constexpr unsigned ed_direction_shift  = 11;
    constexpr uint32_t ed_direction_mask   = 0x3u << ed_direction_shift;
    constexpr unsigned ed_speed_shift      = 13;
    constexpr uint32_t ed_speed_mask       = 0x3u << ed_speed_shift;
    constexpr uint32_t ed_skip             = 1u << 14;
    constexpr uint32_t ed_format           = 1u << 15;
    constexpr unsigned ed_max_packet_shift = 16;
    constexpr uint32_t ed_max_packet_mask  = 0x7ffu << ed_max_packet_shift;

    // ED direction encoding.  Control endpoints leave it at TD so each TD's
    // own PID selects the stage direction.
    constexpr uint8_t ed_direction_td  = 0;
    constexpr uint8_t ed_direction_out = 1;
    constexpr uint8_t ed_direction_in  = 2;

    // ED speed encoding.
    constexpr uint8_t ed_speed_full = 0;
    constexpr uint8_t ed_speed_low  = 1;

    constexpr uint32_t ed_pointer_mask = 0xfffffff0u;
    constexpr uint32_t ed_head_halted  = 1u;
    constexpr uint32_t ed_head_toggle  = 2u;

    // ---- Transfer descriptor ----
    constexpr unsigned td_cc_shift = 28;
    constexpr uint32_t td_cc_mask  = 0xfu << td_cc_shift;
    constexpr unsigned td_ec_shift = 26;
    constexpr uint32_t td_ec_mask  = 0x3u << td_ec_shift;
    constexpr uint32_t td_t_mask   = 0x3u << 24;
    constexpr uint32_t td_t_data0  = 0x2u << 24;
    constexpr uint32_t td_t_data1  = 0x3u << 24;
    constexpr uint32_t td_t_toggle = 0x0u << 24;
    constexpr unsigned td_di_shift = 21;
    constexpr uint32_t td_di_mask  = 0x7u << td_di_shift;
    constexpr unsigned td_dp_shift = 19;
    constexpr uint32_t td_dp_mask  = 0x3u << td_dp_shift;
    constexpr uint32_t td_dp_setup = 0x0u << td_dp_shift;
    constexpr uint32_t td_dp_out   = 0x1u << td_dp_shift;
    constexpr uint32_t td_dp_in    = 0x2u << td_dp_shift;
    constexpr uint32_t td_rounding = 1u << 18;
    constexpr uint32_t td_done     = 1u << 17;
    constexpr uint32_t td_iso      = 1u << 16;

    // Completion codes written by the host controller.
    constexpr uint8_t td_cc_no_error              = 0x0;
    constexpr uint8_t td_cc_crc                   = 0x1;
    constexpr uint8_t td_cc_bit_stuffing          = 0x2;
    constexpr uint8_t td_cc_data_toggle_mismatch  = 0x3;
    constexpr uint8_t td_cc_stall                 = 0x4;
    constexpr uint8_t td_cc_device_not_responding = 0x5;
    constexpr uint8_t td_cc_pid_check_failure     = 0x6;
    constexpr uint8_t td_cc_unexpected_pid        = 0x7;
    constexpr uint8_t td_cc_data_overrun          = 0x8;
    constexpr uint8_t td_cc_data_underrun         = 0x9;
    constexpr uint8_t td_cc_buffer_overrun        = 0xc;
    constexpr uint8_t td_cc_buffer_underrun       = 0xd;
    constexpr uint8_t td_cc_not_accessed          = 0xf;

    struct ed {
        uint32_t control;
        uint32_t tail;
        uint32_t head;
        uint32_t next;
    };

    struct td {
        uint32_t control;
        uint32_t buffer;
        uint32_t next;
        uint32_t buffer_end;
    };

    /// Host Controller Communications Area.  The controller writes the frame
    /// number and the done queue here; software owns the 32-entry interrupt
    /// table.  It must be 256-byte aligned (a dma_buffer page is 4096-byte
    /// aligned).
    struct hcca {
        uint32_t interrupt[32];
        uint16_t frame;
        uint16_t pad;
        uint32_t done;
        uint8_t  reserved[120];
    };

    static_assert(sizeof(ed) == 16, "OHCI endpoint descriptor is 16 bytes");
    static_assert(sizeof(td) == 16, "OHCI transfer descriptor is 16 bytes");
    static_assert(sizeof(hcca) == 256, "OHCI HCCA is 256 bytes");
    static_assert(__builtin_offsetof(hcca, frame) == 128, "HCCA frame offset");
    static_assert(__builtin_offsetof(hcca, done) == 132, "HCCA done offset");

    /// Program an endpoint descriptor.  `direction` is one of the
    /// ed_direction values; control endpoints use ed_direction_td.
    constexpr uint32_t make_ed_control(uint8_t address, uint8_t endpoint,
                                       uint8_t direction, uint8_t speed,
                                       uint16_t max_packet) {
        return (static_cast<uint32_t>(address) & ed_address_mask) |
               ((static_cast<uint32_t>(endpoint) << ed_endpoint_shift) &
                ed_endpoint_mask) |
               ((static_cast<uint32_t>(direction) << ed_direction_shift) &
                ed_direction_mask) |
               ((static_cast<uint32_t>(speed) << ed_speed_shift) & ed_speed_mask) |
               ((static_cast<uint32_t>(max_packet) << ed_max_packet_shift) &
                ed_max_packet_mask);
    }

    /// Build a transfer descriptor control word.  The condition code starts
    /// as td_cc_not_accessed so software can tell a retired TD from a queued
    /// one; the controller overwrites it with the completion status.
    constexpr uint32_t make_td_control(uint32_t pid, uint32_t toggle,
                                       unsigned error_count     = 3,
                                       unsigned delay_interrupt = 0,
                                       bool     buffer_rounding = false) {
        return (static_cast<uint32_t>(td_cc_not_accessed) << td_cc_shift) |
               ((error_count & 0x3u) << td_ec_shift) | (toggle & td_t_mask) |
               ((delay_interrupt & 0x7u) << td_di_shift) | (pid & td_dp_mask) |
               (buffer_rounding ? td_rounding : 0u);
    }

    constexpr uint8_t td_condition(uint32_t control) {
        return static_cast<uint8_t>((control & td_cc_mask) >> td_cc_shift);
    }

    constexpr bool td_retired(uint32_t control) {
        return td_condition(control) != td_cc_not_accessed;
    }

    constexpr bool td_failed(uint32_t control) {
        const uint8_t condition = td_condition(control);

        return condition != td_cc_no_error && condition != td_cc_not_accessed &&
               condition != td_cc_data_underrun;
    }

    /// Fill one transfer descriptor.  A zero-length stage keeps both buffer
    /// pointers zero; the controller derives the transfer length from the
    /// buffer range.
    inline void fill_td(td& entry, uint32_t next, uint32_t control, uint32_t buffer,
                        uint32_t buffer_end) {
        entry.control    = control;
        entry.buffer     = buffer;
        entry.next       = next;
        entry.buffer_end = buffer_end;
    }

    /// Bytes a retired TD moved: the controller advanced the current buffer
    /// pointer towards the end pointer, and zeroed it once the whole range
    /// moved.
    constexpr uint32_t td_transferred(uint32_t buffer, uint32_t buffer_end,
                                      uint32_t length) {
        if (buffer == 0)
            return length;

        if (buffer_end < buffer)
            return 0;

        const uint32_t remaining = buffer_end - buffer + 1;

        return length >= remaining ? length - remaining : 0;
    }

    // ---- Transfer engine ----
    //
    // The controller methods below the register layer only decide what goes
    // into the descriptors and what a retired chain means.  Those decisions
    // live here, away from MMIO registers and DMA memory, so the host unit
    // test can exercise them without a controller.

    /// Outcome of one transfer, filled from the retired descriptors.
    struct transfer_result {
        bool     completed   = false;
        bool     failed      = false;
        uint32_t transferred = 0;
    };

    /// PID of a control transfer's status stage: it moves data the opposite
    /// way of the data stage, and a transfer without a data stage ends with
    /// the zero-length IN.
    constexpr uint32_t control_status_pid(bool has_data, bool data_in) {
        return has_data && data_in ? td_dp_out : td_dp_in;
    }

    /// Fill the setup/data/status chain of one control transfer.  `data` is
    /// null when the transfer has no data stage: the setup stage then chains
    /// straight to the status stage.  The addresses are the descriptors'
    /// 32-bit DMA addresses, the buffers the 32-bit DMA addresses of their
    /// payloads.
    inline void build_control_tds(td& setup, td* data, td& status, uint32_t data_address,
                                  uint32_t status_address, uint32_t setup_buffer,
                                  uint32_t data_buffer, uint16_t length, bool data_in) {
        const bool has_data = data != nullptr;

        // Setup stage: 8 bytes OUT with DATA0.
        fill_td(setup, has_data ? data_address : status_address,
                make_td_control(td_dp_setup, td_t_data0), setup_buffer, setup_buffer + 7);

        if (has_data) {
            // Data stage: DATA1.  An IN stage rounds the buffer end down to
            // the last byte the device may write; the controller only writes
            // whole packets into it.  A zero-length stage keeps both buffer
            // pointers zero.
            fill_td(*data, status_address,
                    make_td_control(data_in ? td_dp_in : td_dp_out, td_t_data1, 3, 0,
                                    data_in),
                    length != 0 ? data_buffer : 0,
                    length != 0 ? data_buffer + length - 1 : 0);
        }

        // Status stage: zero length, DATA1, opposite direction.
        fill_td(status, 0,
                make_td_control(control_status_pid(has_data, data_in), td_t_data1), 0, 0);
    }

    /// Merge a retired control chain into its transfer result.  `result` is
    /// what the schedule loop observed (completed, and already failed when
    /// the endpoint could not be unlinked); the descriptors add the
    /// controller's completion codes and the byte count of the data stage.
    inline transfer_result summarize_control(transfer_result result, const td& setup,
                                             const td* data, const td& status,
                                             uint32_t length) {
        if (!result.completed)
            return result;

        result.failed =
            result.failed || td_failed(setup.control) || td_failed(status.control);

        if (data != nullptr) {
            result.failed      = result.failed || td_failed(data->control);
            result.transferred = td_transferred(data->buffer, data->buffer_end, length);
        }

        return result;
    }

    /// Merge a retired bulk descriptor into its transfer result and carry the
    /// endpoint's data toggle forward.  A failed transfer leaves the toggle
    /// alone: the next attempt repeats the same packet.
    inline transfer_result summarize_bulk(transfer_result result, const td& entry,
                                          uint32_t length, uint16_t max_packet,
                                          bool& toggle) {
        if (!result.completed)
            return result;

        result.failed      = result.failed || td_failed(entry.control);
        result.transferred = td_transferred(entry.buffer, entry.buffer_end, length);

        if (!result.failed)
            toggle =
                astia::usb::advance_data_toggle(toggle, result.transferred, max_packet);

        return result;
    }

    /// Probe the Allwinner A10 OHCI controllers and enumerate the devices
    /// attached to them.  Returns the number of enumerated devices, or a
    /// negative errno when no controller could be started.
    int probe_sun4i();
} // namespace astia::usb::ohci
