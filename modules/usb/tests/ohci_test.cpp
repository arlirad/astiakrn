#include "../ohci.hpp"

#include <cassert>
#include <stdint.h>

using namespace astia::usb::ohci;

namespace {
    void test_layout() {
        assert(__builtin_offsetof(ed, control) == 0);
        assert(__builtin_offsetof(ed, tail) == 4);
        assert(__builtin_offsetof(ed, head) == 8);
        assert(__builtin_offsetof(ed, next) == 12);

        assert(__builtin_offsetof(td, control) == 0);
        assert(__builtin_offsetof(td, buffer) == 4);
        assert(__builtin_offsetof(td, next) == 8);
        assert(__builtin_offsetof(td, buffer_end) == 12);

        assert(__builtin_offsetof(hcca, frame) == 128);
        assert(__builtin_offsetof(hcca, done) == 132);
        assert(sizeof(hcca) == 256);
    }

    void test_ed_encoding() {
        const uint32_t control =
            make_ed_control(5, 3, ed_direction_in, ed_speed_full, 64);

        assert((control & ed_address_mask) == 5);
        assert(((control & ed_endpoint_mask) >> ed_endpoint_shift) == 3);
        assert(((control & ed_direction_mask) >> ed_direction_shift) == ed_direction_in);
        assert(((control & ed_speed_mask) >> ed_speed_shift) == ed_speed_full);
        assert(((control & ed_max_packet_mask) >> ed_max_packet_shift) == 64);
        assert((control & ed_skip) == 0);
        assert((control & ed_format) == 0);

        const uint32_t low = make_ed_control(1, 0, ed_direction_td, ed_speed_low, 8);

        assert(((low & ed_speed_mask) >> ed_speed_shift) == ed_speed_low);
        assert(((low & ed_direction_mask) >> ed_direction_shift) == ed_direction_td);
    }

    void test_td_encoding() {
        const uint32_t setup = make_td_control(td_dp_setup, td_t_data0);

        assert(td_condition(setup) == td_cc_not_accessed);
        assert(!td_retired(setup));
        assert(!td_failed(setup));
        assert((setup & td_dp_mask) == td_dp_setup);
        assert((setup & td_t_mask) == td_t_data0);

        const uint32_t in = make_td_control(td_dp_in, td_t_data1, 3, 0, true);

        assert((in & td_dp_mask) == td_dp_in);
        assert((in & td_t_mask) == td_t_data1);
        assert((in & td_rounding) != 0);
        assert((in & td_di_mask) == 0);
        assert(((in & td_ec_mask) >> td_ec_shift) == 3);

        // A successful completion is retired but not failed.
        uint32_t done = in & ~td_cc_mask;

        assert(td_retired(done));
        assert(!td_failed(done));

        // Short IN data with rounding is reported as a data underrun and is
        // still a successful transfer.
        const uint32_t underrun =
            (done & ~td_cc_mask) |
            (static_cast<uint32_t>(td_cc_data_underrun) << td_cc_shift);

        assert(td_retired(underrun));
        assert(!td_failed(underrun));

        // Stalls and protocol errors fail the transfer.
        const uint8_t failures[] = {td_cc_stall, td_cc_crc, td_cc_device_not_responding,
                                    td_cc_unexpected_pid};

        for (uint8_t code : failures) {
            const uint32_t failed =
                (done & ~td_cc_mask) | (static_cast<uint32_t>(code) << td_cc_shift);

            assert(td_retired(failed));
            assert(td_failed(failed));
        }
    }

    void test_td_fill() {
        td entry{};

        fill_td(entry, 0x40, 0xdeadbeefu, 0x40100010u, 0x4010001f);

        assert(entry.control == 0xdeadbeefu);
        assert(entry.buffer == 0x40100010u);
        assert(entry.next == 0x40);
        assert(entry.buffer_end == 0x4010001f);

        fill_td(entry, 0, 0, 0, 0);

        assert(entry.control == 0);
        assert(entry.buffer == 0);
        assert(entry.next == 0);
        assert(entry.buffer_end == 0);
    }

    void test_pointer_encoding() {
        assert(ed_pointer_mask == 0xfffffff0u);
        assert(ed_head_halted == 1u);
        assert(ed_head_toggle == 2u);
        // Ownership change status lives in bits 17:16, not next to OCR.
        assert(command_soc == 0x00030000u);
    }

    void test_bytes_transferred() {
        // The controller cleared the buffer pointer: everything moved.
        assert(td_transferred(0, 0, 36) == 36);
        // No movement: the whole range is still outstanding.
        assert(td_transferred(0x1000, 0x100f, 16) == 0);
        // Eight bytes moved on a sixteen-byte transfer.
        assert(td_transferred(0x1008, 0x100f, 16) == 8);
        // A bogus end pointer cannot invent a transfer.
        assert(td_transferred(0x1010, 0x100f, 16) == 0);
    }

    void test_data_toggle_advance() {
        // A short packet is a successful transaction: it flips the toggle
        // like any other packet (R1 note on astia#1170).
        assert(astia::usb::advance_data_toggle(false, 31, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 36, 64) == false);
        // Several packets flip once each: an even count lands back on the
        // original value.
        assert(astia::usb::advance_data_toggle(false, 100, 64) == false);
        assert(astia::usb::advance_data_toggle(true, 100, 64) == true);
        // A full packet flips it, and so does every complete packet run.
        assert(astia::usb::advance_data_toggle(false, 64, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 64, 64) == false);
        assert(astia::usb::advance_data_toggle(false, 128, 64) == false);
        assert(astia::usb::advance_data_toggle(true, 128, 64) == true);
        assert(astia::usb::advance_data_toggle(false, 129, 64) == true);
        // A zero-byte success is one zero-length packet.
        assert(astia::usb::advance_data_toggle(false, 0, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 0, 64) == false);
        // No packet size: the toggle is unchanged.
        assert(astia::usb::advance_data_toggle(false, 8, 0) == false);
        assert(astia::usb::advance_data_toggle(true, 8, 0) == true);
        // The packet count must not overflow at the top of the 32-bit range:
        // 0xffffffff bytes on a 0xffff-byte pipe is 65537 packets (odd).
        assert(astia::usb::advance_data_toggle(false, 0xffffffffu, 0xffff) == true);
        assert(astia::usb::advance_data_toggle(true, 0xffffffffu, 0xffff) == false);
    }
} // namespace

int main() {
    test_layout();
    test_ed_encoding();
    test_td_encoding();
    test_td_fill();
    test_pointer_encoding();
    test_bytes_transferred();
    test_data_toggle_advance();

    return 0;
}
