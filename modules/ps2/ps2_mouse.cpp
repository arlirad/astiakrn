#include "ps2_mouse.hpp"

namespace astia::ps2 {
    namespace {
        constexpr u8 flag_sync       = 0x08;
        constexpr u8 flag_x_negative = 0x10;
        constexpr u8 flag_y_negative = 0x20;
        constexpr u8 flag_x_overflow = 0x40;
        constexpr u8 flag_y_overflow = 0x80;

        constexpr u8 button_mask = 0x07;

        /// 9-bit two's-complement delta: the status sign bit is the ninth bit.
        i16 extend_delta(u8 low, bool negative) {
            const i16 value = static_cast<i16>(low);

            return negative ? static_cast<i16>(value - 0x100) : value;
        }

        i16 overflow_delta(bool negative, bool overflow, i16 value) {
            if (!overflow)
                return value;

            return negative ? static_cast<i16>(-256) : static_cast<i16>(255);
        }
    } // namespace

    ps2_error ps2_mouse::reset_to_defaults() {
        const ps2_error reset = _controller.reset_mouse();

        if (reset != ps2_error::none)
            return reset;

        // Defaults also stop streaming, so the format negotiation below sees
        // only command replies.
        return _controller.mouse_command(0xF6);
    }

    ps2_error ps2_mouse::select_packet_format() {
        static constexpr u8 wheel_rates[] = {200, 100, 80};

        for (const u8 rate : wheel_rates) {
            const ps2_error result = _controller.set_mouse_sample_rate(rate);

            if (result != ps2_error::none)
                return result;
        }

        u8 id = 0;

        const ps2_error result = _controller.get_mouse_id(id);

        if (result != ps2_error::none)
            return result;

        if (id == 3) {
            _packet_size = 4;

            return ps2_error::none;
        }

        _packet_size = 3;

        if (id == 0)
            return ps2_error::none;

        // An Explorer mouse reports a 5-byte packet this driver does not
        // parse. Reset it to the plain 3-byte protocol instead of desyncing.
        return reset_to_defaults();
    }

    ps2_error ps2_mouse::initialize() {
        ps2_error result = reset_to_defaults();

        if (result != ps2_error::none)
            return result;

        result = select_packet_format();

        if (result != ps2_error::none) {
            // A device that refused the wheel sequence is still a usable
            // 3-byte mouse once it is back in its default state.
            const ps2_error recovered = reset_to_defaults();

            if (recovered != ps2_error::none)
                return result;

            _packet_size = 3;
        }

        return _controller.enable_mouse_streaming();
    }

    void ps2_mouse::reset_packet() {
        _length = 0;
    }

    bool ps2_mouse::emit_packet() {
        const u8 status = _packet[0];

        const bool x_negative = (status & flag_x_negative) != 0;
        const bool y_negative = (status & flag_y_negative) != 0;

        const i16 raw_x = extend_delta(_packet[1], x_negative);
        const i16 raw_y = extend_delta(_packet[2], y_negative);

        astia::input::pointer_event event{};

        event.dx = overflow_delta(x_negative, (status & flag_x_overflow) != 0, raw_x);

        // The device reports y up; the input vocabulary is screen oriented.
        event.dy = static_cast<i16>(
            -overflow_delta(y_negative, (status & flag_y_overflow) != 0, raw_y));

        event.buttons = static_cast<u8>(status & button_mask);

        if (_packet_size == 4) {
            const u8 wheel = _packet[3];
            const u8 low   = static_cast<u8>(wheel & 0x0F);

            event.wheel = static_cast<i8>((low & 0x08) != 0 ? static_cast<i16>(low) - 0x10
                                                            : static_cast<i16>(low));

            if ((wheel & 0x10) != 0)
                event.buttons = static_cast<u8>(event.buttons |
                                                astia::input::pointer_button::extra_1);

            if ((wheel & 0x20) != 0)
                event.buttons = static_cast<u8>(event.buttons |
                                                astia::input::pointer_button::extra_2);
        }

        return _sink.write(event);
    }

    bool ps2_mouse::feed(u8 byte) {
        if (_length == 0) {
            // Every packet starts with a byte whose bit 3 is set. Anything
            // else is a stray byte from a broken packet or a desync.
            if ((byte & flag_sync) == 0)
                return true;

            _packet[0] = byte;
            _length    = 1;

            return true;
        }

        _packet[_length++] = byte;

        if (_length < _packet_size)
            return true;

        const bool accepted = emit_packet();

        reset_packet();

        return accepted;
    }

    u32 ps2_mouse::irq() {
        u32 drained = 0;

        for (; drained < max_drain_bytes; ++drained) {
            u8 byte = 0;

            if (!_controller.read_aux_byte(byte))
                break;

            (void) feed(byte);
        }

        return drained;
    }
} // namespace astia::ps2
