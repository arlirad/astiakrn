#include "ps2_keyboard.hpp"

namespace astia::ps2 {
    ps2_error ps2_keyboard::initialize() {
        const ps2_error reset = _controller.reset_keyboard();

        if (reset != ps2_error::none)
            return reset;

        const ps2_error scancode = _controller.set_scancode_set(2);

        if (scancode != ps2_error::none)
            return scancode;

        return _controller.enable_scanning();
    }

    u32 ps2_keyboard::irq() {
        u32 drained = 0;

        for (; drained < max_drain_bytes; ++drained) {
            u8 byte = 0;

            if (!_controller.read_scan_code(byte))
                break;

            (void) feed(byte);
        }

        return drained;
    }

    bool ps2_keyboard::feed(u8 byte) {
        const key_event event = _decoder.feed(byte);

        if (!event.valid())
            return true;

        return _sink.write(event);
    }
} // namespace astia::ps2
