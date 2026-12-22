#include "../uhci.hpp"

#include <cassert>
#include <stdint.h>

using namespace astia::usb::uhci;

namespace {
    void test_layout() {
        assert(__builtin_offsetof(queue_head, link) == 0);
        assert(__builtin_offsetof(queue_head, element) == 4);

        assert(__builtin_offsetof(transfer_descriptor, link) == 0);
        assert(__builtin_offsetof(transfer_descriptor, status) == 4);
        assert(__builtin_offsetof(transfer_descriptor, token) == 8);
        assert(__builtin_offsetof(transfer_descriptor, buffer) == 12);

        // The controller requires 16-byte alignment of both structures; the
        // queue head itself is only two dwords.
        assert(sizeof(queue_head) == 8);
        assert(sizeof(transfer_descriptor) == 16);
    }

    void test_link_pointers() {
        // A terminated schedule entry has only the T bit.
        assert(link_terminate == 1u);
        // A queue head link keeps the Q bit over a 16-byte-aligned address.
        assert(link_to_queue_head(0x12345000) == 0x12345002u);
        assert(link_to_queue_head(0x1234500f) == 0x12345002u);
        // A TD link drops the control bits of a stale pointer.
        assert(link_to_transfer_descriptor(0x12345003) == 0x12345000u);
        assert(link_queue_head == 2u);
        assert(link_depth_first == 4u);
    }

    void test_token_encoding() {
        const uint32_t setup = make_token(pid_setup, 0, 0, false, 8);

        assert(token_pid(setup) == pid_setup);
        assert(token_length(setup) == 8);
        assert(!token_data_toggle(setup));
        assert((setup & token_address_mask) == 0);
        assert((setup & token_endpoint_mask) == 0);

        const uint32_t in = make_token(pid_in, 3, 2, true, 64);

        assert(token_pid(in) == pid_in);
        assert(token_length(in) == 64);
        assert(token_data_toggle(in));
        assert(((in & token_address_mask) >> token_address_shift) == 3);
        assert(((in & token_endpoint_mask) >> token_endpoint_shift) == 2);

        // Zero-length stages store the all-ones length and decode back to 0.
        const uint32_t status = make_token(pid_out, 1, 0, true, 0);

        assert(token_length(status) == 0);
        assert(((status & token_length_mask) >> token_length_shift) == 0x7ffu);

        // The address field is seven bits wide.
        assert(((make_token(pid_in, 0xff, 0, false, 1) & token_address_mask) >>
                token_address_shift) == 0x7fu);
    }

    void test_status_helpers() {
        const uint32_t active = make_td_status(false);

        assert(td_active(active));
        assert(!td_failed(active));
        assert((active & status_error_count_mask) == status_error_count_mask);

        const uint32_t low_speed = make_td_status(true, true, true);

        assert((low_speed & status_low_speed) != 0);
        assert((low_speed & status_complete) != 0);
        assert((low_speed & status_short_packet) != 0);

        // A retired TD carries the actual length and clears Active.
        uint32_t done = active & ~status_active;

        done |= 8u - 1u;

        assert(!td_active(done));
        assert(!td_failed(done));
        assert(actual_length(done) == 8);

        // Zero bytes is the wrapped all-ones field.
        assert(actual_length(status_actual_length_mask) == 0);

        // Every error bit fails the TD.
        assert(td_failed(done | status_stalled));
        assert(td_failed(done | status_crc_error));
        assert(td_failed(done | status_babble));
        assert(td_failed(done | status_buffer_error));
        assert(td_failed(done | status_bitstuff_error));

        // NAK and a short packet are not failures: the TD stays or retires
        // without an error.
        assert(!td_failed(done | status_nak));
        assert(td_active(active | status_nak));
    }

    void test_register_map() {
        assert(reg_command == 0x00);
        assert(reg_status == 0x02);
        assert(reg_interrupt == 0x04);
        assert(reg_frame_number == 0x06);
        assert(reg_frame_list_base == 0x08);
        assert(reg_port_status == 0x10);
        assert(port_status_stride == 2);
        assert((status_write_to_clear & status_halted) == 0);
        assert((port_write_to_clear & port_connected) == 0);
        assert(frame_list_entries * sizeof(uint32_t) == 4096);
    }

    void test_fill_helpers() {
        queue_head head{};

        fill_queue_head(head, link_to_queue_head(0x2000), link_terminate);

        assert(head.link == 0x2002u);
        assert(head.element == link_terminate);

        transfer_descriptor entry{};

        fill_transfer_descriptor(entry, link_terminate, make_td_status(false),
                                 make_token(pid_setup, 0, 0, false, 8), 0x3000);
        assert(entry.link == link_terminate);
        assert(td_active(entry.status));
        assert(token_pid(entry.token) == pid_setup);
        assert(entry.buffer == 0x3000);
    }

    void test_data_toggle_advance() {
        // A short packet is a successful packet, so it flips the toggle too.
        assert(astia::usb::advance_data_toggle(false, 31, 64));
        assert(!astia::usb::advance_data_toggle(true, 36, 64));
        assert(astia::usb::advance_data_toggle(false, 1, 8));
        // A full packet flips it, and so does every even packet run.
        assert(astia::usb::advance_data_toggle(false, 64, 64));
        assert(!astia::usb::advance_data_toggle(true, 64, 64));
        assert(!astia::usb::advance_data_toggle(false, 128, 64));
        assert(astia::usb::advance_data_toggle(true, 128, 64));
        // Two packets (the second short) land back on the same bit.
        assert(!astia::usb::advance_data_toggle(false, 9, 8));
        assert(astia::usb::advance_data_toggle(true, 9, 8));
        // A completed zero-length packet is one packet, so it flips too.
        assert(astia::usb::advance_data_toggle(false, 0, 64));
        assert(!astia::usb::advance_data_toggle(true, 0, 64));
        // No packet size: the toggle is unchanged.
        assert(!astia::usb::advance_data_toggle(false, 8, 0));
        // The packet count cannot overflow: 0xffffffff over 0xffff is an odd
        // number of packets (0x10001), so the toggle flips.
        assert(astia::usb::advance_data_toggle(false, 0xffffffffu, 0xffffu));
        assert(!astia::usb::advance_data_toggle(true, 0xffffffffu, 0xffffu));
        // A control data stage that is an even number of packets keeps it.
        assert(astia::usb::advance_data_toggle(true, 64, 8));
        assert(!astia::usb::advance_data_toggle(true, 72, 8));
    }

    void test_interrupt_state() {
        interrupt_state state{};

        // An active TD is a NAK: the poll waits and changes nothing.
        assert(state.step(make_td_status(false), 8, 8) == interrupt_action::wait);
        assert(!state.toggle);
        assert(state.failures == 0);

        // A full 8-byte packet flips DATA0 to DATA1.
        uint32_t done = (make_td_status(false) & ~status_active) | (8u - 1u);

        assert(state.step(done, 8, 8) == interrupt_action::report);
        assert(state.toggle);
        assert(state.length == 8);

        // A short packet still flips: one successful packet.
        done = (make_td_status(false) & ~status_active) | (4u - 1u);

        assert(state.step(done, 8, 8) == interrupt_action::report);
        assert(!state.toggle);
        assert(state.length == 4);

        // A zero-length packet is still one completed packet: it flips.
        done = (make_td_status(false) & ~status_active) | status_actual_length_mask;

        assert(state.step(done, 8, 8) == interrupt_action::report);
        assert(state.toggle);
        assert(state.length == 0);

        // The report length is clamped to the buffer.
        done = (make_td_status(false) & ~status_active) | (8u - 1u);

        assert(state.step(done, 8, 4) == interrupt_action::report);
        assert(state.length == 4);

        // Failures retry with the same toggle and give up at the limit.
        state.reset();

        const uint32_t crc_error =
            (make_td_status(false) & ~status_active) | status_crc_error;

        for (unsigned attempt = 1; attempt < interrupt_failure_limit; ++attempt) {
            assert(state.step(crc_error, 8, 8) == interrupt_action::retry);
            assert(!state.toggle);
        }

        assert(state.step(crc_error, 8, 8) == interrupt_action::give_up);
        assert(state.failures == interrupt_failure_limit);
        assert(state.last_status == crc_error);

        // A success clears the error history and resumes delivery.
        assert(state.step(done, 8, 8) == interrupt_action::report);
        assert(state.failures == 0);

        // A stall is final: no retries, the toggle returns to DATA0 for a
        // restart after the halt is cleared, and the status is kept for the
        // give-up log.
        const uint32_t stalled =
            (make_td_status(false) & ~status_active) | status_stalled;

        state.reset();
        assert(state.step(done, 8, 8) == interrupt_action::report);
        assert(state.toggle);
        assert(state.step(stalled, 8, 8) == interrupt_action::give_up);
        assert(!state.toggle);
        assert(state.failures == 1);
        assert(state.last_status == stalled);
    }

    void test_port_scan_events() {
        // Nothing attached and no record: nothing to do.
        assert(port_event_for(false, false, false) == port_event::none);
        // A disconnect tears the record down.
        assert(port_event_for(false, true, true) == port_event::detach);
        // A fresh connection enumerates.
        assert(port_event_for(true, true, false) == port_event::enumerate);
        assert(port_event_for(true, false, false) == port_event::enumerate);
        // A recorded port is left alone...
        assert(port_event_for(true, false, true) == port_event::none);
        // ...unless a connect change shows a fast swap: detach first, then
        // enumerate on the next call.
        assert(port_event_for(true, true, true) == port_event::detach);
        assert(port_event_for(true, false, false) == port_event::enumerate);
    }

    void test_terminate_handshake() {
        // A terminated element needs no rewrite.
        assert(!terminate_retry(link_terminate, 0));
        // A late controller element update is rewritten until it sticks.
        assert(terminate_retry(link_to_transfer_descriptor(0x2000), 0));
        assert(
            terminate_retry(link_to_transfer_descriptor(0x2000), terminate_attempts - 1));
        // The handshake gives up at the limit.
        assert(!terminate_retry(link_to_transfer_descriptor(0x2000), terminate_attempts));
    }

    void test_rw10_command() {
        uint8_t command[10]{};

        make_rw10_command(command, 0x12345678, 0x0102, false);
        assert(command[0] == scsi_read10);
        assert(command[2] == 0x12 && command[3] == 0x34 && command[4] == 0x56 &&
               command[5] == 0x78);
        assert(command[7] == 0x01 && command[8] == 0x02);
        assert(command[1] == 0 && command[6] == 0 && command[9] == 0);

        make_rw10_command(command, 0xffffffff, 0xffff, true);
        assert(command[0] == scsi_write10);
        assert(command[2] == 0xff && command[5] == 0xff);
        assert(command[7] == 0xff && command[8] == 0xff);
    }
} // namespace

int main() {
    test_layout();
    test_link_pointers();
    test_token_encoding();
    test_status_helpers();
    test_register_map();
    test_fill_helpers();
    test_data_toggle_advance();
    test_interrupt_state();
    test_port_scan_events();
    test_terminate_handshake();
    test_rw10_command();

    return 0;
}
