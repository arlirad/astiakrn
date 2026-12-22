#include "../ohci.hpp"

#include <cassert>
#include <stdint.h>

using namespace astia::usb::ohci;

// Host-side tests for the OHCI transfer engine: the control chain the driver
// programs and the way retired descriptors are folded back into a result.
// The engine helpers are pure (no MMIO, no DMA), so they run unmodified on
// the host; the controller methods that call them are the ones the hardware
// exercises.
namespace {
    constexpr uint32_t data_td_address   = 0x40001010;
    constexpr uint32_t status_td_address = 0x40001020;
    constexpr uint32_t setup_buffer      = 0x40100000;
    constexpr uint32_t data_buffer       = 0x40100080;

    /// The control word a controller writes back when it retires a TD with
    /// `condition`.
    uint32_t retired(uint32_t control, uint8_t condition) {
        return (control & ~td_cc_mask) |
               (static_cast<uint32_t>(condition) << td_cc_shift);
    }

    void test_status_pid() {
        // No data stage: the device always gets the zero-length IN.
        assert(control_status_pid(false, false) == td_dp_in);
        assert(control_status_pid(false, true) == td_dp_in);
        // OUT data stage: the status stage reads the zero-length IN.
        assert(control_status_pid(true, false) == td_dp_in);
        // IN data stage: the status stage writes the zero-length OUT.
        assert(control_status_pid(true, true) == td_dp_out);
    }

    void test_control_chain_without_data() {
        td setup{};
        td status{};

        build_control_tds(setup, nullptr, status, 0, status_td_address, setup_buffer,
                          data_buffer, 0, false);

        // The setup stage chains straight to the status stage: 8 bytes OUT
        // with DATA0.
        assert(setup.next == status_td_address);
        assert((setup.control & td_dp_mask) == td_dp_setup);
        assert((setup.control & td_t_mask) == td_t_data0);
        assert(setup.buffer == setup_buffer);
        assert(setup.buffer_end == setup_buffer + 7);

        // The status stage is the zero-length IN and ends the chain.
        assert(status.next == 0);
        assert((status.control & td_dp_mask) == td_dp_in);
        assert((status.control & td_t_mask) == td_t_data1);
        assert(status.buffer == 0);
        assert(status.buffer_end == 0);

        // A queued chain is not retired: the completion code is not-accessed.
        assert(!td_retired(setup.control));
        assert(!td_retired(status.control));
    }

    void test_control_chain_out_data() {
        td setup{};
        td data{};
        td status{};

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, 31, false);

        assert(setup.next == data_td_address);
        assert(data.next == status_td_address);

        // Data stage: DATA1 OUT over the exact buffer range, no rounding.
        assert((data.control & td_dp_mask) == td_dp_out);
        assert((data.control & td_t_mask) == td_t_data1);
        assert((data.control & td_rounding) == 0);
        assert(data.buffer == data_buffer);
        assert(data.buffer_end == data_buffer + 30);

        // After an OUT data stage the host sends the zero-length IN.
        assert((status.control & td_dp_mask) == td_dp_in);
    }

    void test_control_chain_in_data() {
        td setup{};
        td data{};
        td status{};

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, 36, true);

        // IN data stage: DATA1 IN with buffer rounding so a short packet is
        // accepted instead of overrunning the buffer.
        assert((data.control & td_dp_mask) == td_dp_in);
        assert((data.control & td_t_mask) == td_t_data1);
        assert((data.control & td_rounding) != 0);
        assert(data.buffer == data_buffer);
        assert(data.buffer_end == data_buffer + 35);

        // After an IN data stage the host sends the zero-length OUT.
        assert((status.control & td_dp_mask) == td_dp_out);
    }

    void test_control_chain_zero_length_data() {
        td setup{};
        td data{};
        td status{};

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, 0, true);

        // A zero-length data stage has no buffer range at all.
        assert(data.buffer == 0);
        assert(data.buffer_end == 0);
        assert(td_transferred(data.buffer, data.buffer_end, 0) == 0);
    }

    void test_control_summary_success() {
        td setup{};
        td data{};
        td status{};

        const uint32_t length = 36;

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, length, true);

        // Every stage retired cleanly and the whole IN range moved: the
        // controller zeroes the buffer pointer once the transfer completes.
        setup.control  = retired(setup.control, td_cc_no_error);
        data.control   = retired(data.control, td_cc_no_error);
        status.control = retired(status.control, td_cc_no_error);
        data.buffer    = 0;

        transfer_result result{.completed = true};

        result = summarize_control(result, setup, &data, status, length);

        assert(result.completed);
        assert(!result.failed);
        assert(result.transferred == length);
    }

    void test_control_summary_short_in() {
        td setup{};
        td data{};
        td status{};

        const uint32_t length = 36;

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, length, true);

        setup.control  = retired(setup.control, td_cc_no_error);
        data.control   = retired(data.control, td_cc_data_underrun);
        status.control = retired(status.control, td_cc_no_error);
        data.buffer    = data_buffer + 20;

        transfer_result result{.completed = true};

        result = summarize_control(result, setup, &data, status, length);

        // A short IN packet is a data underrun: successful, and the advanced
        // buffer pointer says how much arrived.
        assert(!result.failed);
        assert(result.transferred == 20);
    }

    void test_control_summary_failures() {
        td setup{};
        td data{};
        td status{};

        const uint32_t length = 8;

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, length, true);

        setup.control  = retired(setup.control, td_cc_no_error);
        data.control   = retired(data.control, td_cc_no_error);
        status.control = retired(status.control, td_cc_no_error);

        // A stall on any stage fails the transfer, even when the others are
        // clean.
        const uint8_t failures[] = {td_cc_stall, td_cc_crc, td_cc_device_not_responding};

        for (uint8_t code : failures) {
            const uint32_t clean_setup  = setup.control;
            const uint32_t clean_data   = data.control;
            const uint32_t clean_status = status.control;

            setup.control = retired(setup.control, code);

            transfer_result result{.completed = true};

            assert(summarize_control(result, setup, &data, status, length).failed);

            setup.control = clean_setup;
            data.control  = retired(data.control, code);

            result = transfer_result{.completed = true};

            assert(summarize_control(result, setup, &data, status, length).failed);

            data.control   = clean_data;
            status.control = retired(status.control, code);

            result = transfer_result{.completed = true};

            assert(summarize_control(result, setup, &data, status, length).failed);

            status.control = clean_status;
        }
    }

    void test_control_summary_unlinked_failure() {
        td setup{};
        td status{};

        setup.control  = retired(setup.control, td_cc_no_error);
        status.control = retired(status.control, td_cc_no_error);

        // run() could not unlink the endpoint: the failure survives clean
        // completion codes.
        transfer_result result{.completed = true, .failed = true};

        result = summarize_control(result, setup, nullptr, status, 0);

        assert(result.failed);
        assert(result.transferred == 0);
    }

    void test_control_summary_not_completed() {
        td setup{};
        td data{};
        td status{};

        const uint32_t length = 36;

        build_control_tds(setup, &data, status, data_td_address, status_td_address,
                          setup_buffer, data_buffer, length, true);

        // Nothing retired: the summary stays empty even if the descriptors
        // look clean.
        const transfer_result result =
            summarize_control(transfer_result{}, setup, &data, status, length);

        assert(!result.completed);
        assert(!result.failed);
        assert(result.transferred == 0);
    }

    void test_bulk_summary_toggle() {
        td entry{};

        const uint16_t max_packet = 64;

        entry.control = retired(make_td_control(td_dp_in, td_t_toggle), td_cc_no_error);

        // A full packet flips the toggle.
        bool toggle = false;

        entry.buffer = 0;

        transfer_result result{.completed = true};

        result = summarize_bulk(result, entry, max_packet, max_packet, toggle);

        assert(result.transferred == max_packet);
        assert(toggle == true);

        // A short IN packet retires with data underrun: still successful, and
        // still exactly one flip.
        entry.control    = retired(entry.control, td_cc_data_underrun);
        entry.buffer     = data_buffer + 36;
        entry.buffer_end = data_buffer + 63;
        toggle           = false;
        result           = transfer_result{.completed = true};

        result = summarize_bulk(result, entry, max_packet, max_packet, toggle);

        assert(!result.failed);
        assert(result.transferred == 36);
        assert(toggle == true);

        // Two full packets: an even count lands back on the same toggle.
        entry.control = retired(entry.control, td_cc_no_error);
        entry.buffer  = 0;
        toggle        = false;
        result        = transfer_result{.completed = true};

        result = summarize_bulk(result, entry, 128, max_packet, toggle);

        assert(result.transferred == 128);
        assert(toggle == false);

        // A failed transfer keeps the toggle: the next attempt repeats it.
        entry.control = retired(entry.control, td_cc_stall);
        toggle        = false;
        result        = transfer_result{.completed = true};

        result = summarize_bulk(result, entry, max_packet, max_packet, toggle);

        assert(result.failed);
        assert(toggle == false);

        // Nothing retired: no byte count and no toggle change.
        entry.control = make_td_control(td_dp_in, td_t_toggle);
        toggle        = false;

        result = summarize_bulk(transfer_result{}, entry, max_packet, max_packet, toggle);

        assert(!result.completed);
        assert(result.transferred == 0);
        assert(toggle == false);
    }
} // namespace

int main() {
    test_status_pid();
    test_control_chain_without_data();
    test_control_chain_out_data();
    test_control_chain_in_data();
    test_control_chain_zero_length_data();
    test_control_summary_success();
    test_control_summary_short_in();
    test_control_summary_failures();
    test_control_summary_unlinked_failure();
    test_control_summary_not_completed();
    test_bulk_summary_toggle();

    return 0;
}
