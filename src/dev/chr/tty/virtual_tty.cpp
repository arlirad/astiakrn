#include "virtual_tty.hpp"

#include <astia/api/errno.h>
#include <astia/fs.hpp>

#include "../../../sys/aio.hpp"

namespace astia::dev {
    long virtual_tty::write(const void* buf, u32 len, u64 off) {
        return (_backend != nullptr || console_backend_available())
                   ? tty::write(buf, len, off)
                   : -ENODEV;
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

    void virtual_tty::tty_ready() {
        if (_ready_file != nullptr)
            sys::io_device_ready_context(_ready_file);
    }

    long virtual_tty::tty_speed(speed_t speed) {
        return speed <= B115200 ? 0 : -EINVAL;
    }
} // namespace astia::dev
