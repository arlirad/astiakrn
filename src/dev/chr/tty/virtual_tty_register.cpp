#include <astia/dev/tty_input.hpp>
#include <astia/fs.hpp>

#include "framebuffer_console.hpp"
#include "virtual_terminal.hpp"
#include "virtual_tty.hpp"

namespace astia::dev {
    bool virtual_tty_init() {
        framebuffer_console* display = framebuffer_console_display();
        if (display == nullptr)
            return true;

        return virtual_terminal_init(display) && virtual_terminal_register_console();
    }

    bool serial_console_init(console_backend* backend) {
        return virtual_terminal_bind_serial(backend);
    }

    bool virtual_tty_forward_input(u8 byte) {
        return virtual_terminal_input(byte);
    }

    bool virtual_tty_usb_input(const void* buffer, u32 length) {
        return virtual_terminal_usb_input(buffer, length);
    }

    bool tty_input_write(u8 byte) {
        return virtual_tty_forward_input(byte);
    }

    bool tty_input_has_space() {
        return virtual_terminal_input_has_space();
    }

    u32 tty_terminal_count() {
        return virtual_terminal_count();
    }

    bool tty_switch_terminal(u32 index) {
        return virtual_terminal_switch(index);
    }
} // namespace astia::dev
