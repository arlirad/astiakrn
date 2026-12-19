#include "virtual_tty.hpp"

#include <astia/api/errno.h>
#include <astia/fs.hpp>

#include "../../../sys/aio.hpp"
#include "virtual_terminal.hpp"

namespace astia::dev {
    long virtual_tty::write(const void* buf, u32 len, u64 off) {
        return (_backend != nullptr || console_backend_available())
                   ? tty::write(buf, len, off)
                   : -ENODEV;
    }

    long virtual_tty::ioctl(u64 request, void* argp, usz size) {
        const long result = virtual_terminal_ioctl(request, argp, size);

        if (result != -ENOTTY)
            return result;

        return tty::ioctl(request, argp, size);
    }

    u32 virtual_tty::poll(u32 events, u32 flags) {
        u32 result = tty::poll(events, flags);

        if (_backend == nullptr && !console_backend_available())
            result &= ~static_cast<u32>(POLLOUT);

        return result;
    }

    bool virtual_tty::inject_input(u8 byte) {
        const tty_input_result result = tty_receive(byte);

        if (result == tty_input_result::ready)
            tty_input_ready();

        return result == tty_input_result::ready;
    }

    void virtual_tty::bind_ready_file(fs::file* file) {
        _ready_file = file;
    }

    void virtual_tty::bind_backend(console_backend* backend) {
        _backend = backend;
    }

    bool virtual_tty::tty_putc(u8 byte) {
        if (_backend == nullptr)
            return console_putc(byte);

        const bool written = _backend->write_byte(byte);

        (void) console_mirror_putc(byte);

        return written;
    }

    void virtual_tty::tty_flush_output() {
        if (_backend != nullptr)
            _backend->flush();
    }

    void virtual_tty::tty_input_space() {
        if (_backend != nullptr)
            _backend->input_space();
    }

    void virtual_tty::tty_ready() {
        if (_ready_file != nullptr)
            sys::io_device_ready_context(_ready_file);
    }

    long virtual_tty::tty_speed(speed_t speed) {
        return speed <= B115200 ? 0 : -EINVAL;
    }

    void virtual_tty::tty_window_size(struct winsize& size) const {
        u32 columns = 0;
        u32 rows    = 0;

        if (_backend != nullptr && _backend->window_size(columns, rows) &&
            columns <= 0xffff && rows <= 0xffff) {
            size.ws_row    = static_cast<unsigned short>(rows);
            size.ws_col    = static_cast<unsigned short>(columns);
            size.ws_xpixel = 0;
            size.ws_ypixel = 0;

            return;
        }

        tty::tty_window_size(size);
    }
} // namespace astia::dev
