#include "tty.hpp"

#include <astia/api/termios.h>

namespace astia::ppp {
    core::task<bool> tty_port::attach(mm::shptr<fs::file> tty, core::cltoken token) {
        if (!tty)
            co_return false;

        auto contract = tty->as_ioctlable();
        if (!contract)
            co_return false;

        termios value{};

        auto got = co_await contract->ioctl(TCGETS, &value, sizeof value, token);

        if (!got || got.value < 0)
            co_return false;

        value.c_iflag = 0;
        value.c_oflag = 0;
        value.c_lflag = 0;

        value.c_cflag &= ~static_cast<tcflag_t>(CSIZE | PARENB | CSTOPB);
        value.c_cflag |= CS8 | CREAD | CLOCAL;

        value.c_cc[VMIN]  = 1;
        value.c_cc[VTIME] = 0;

        auto set = co_await contract->ioctl(TCSETS, &value, sizeof value, token);

        if (!set || set.value < 0)
            co_return false;

        _tty       = static_cast<mm::shptr<fs::file>&&>(tty);
        _tx_length = 0;

        co_return true;
    }

    void tty_port::detach() {
        _tty       = {};
        _tx_length = 0;
    }

    bool tty_port::attached() const {
        return static_cast<bool>(_tty);
    }

    void tty_port::bind(serial& value) {
        value.set_port(&tty_port::read, &tty_port::write, this);
        value.set_flush(&tty_port::flush);
    }

    core::task<i64> tty_port::read(void* context, span<u8> buffer, core::cltoken token) {
        auto& port = *static_cast<tty_port*>(context);

        if (!port._tty)
            co_return -ENODEV;

        if (buffer.empty())
            co_return 0;

        auto contract = port._tty->as_readable();
        if (!contract)
            co_return -EBADF;

        fs::buffer chunk{};

        chunk.data   = buffer.data();
        chunk.length = static_cast<u32>(buffer.size());

        const auto result = co_await contract->readv(span<const fs::buffer>(&chunk, 1),
                                                     fs::offset_current, token, false);

        co_return result ? result.value : static_cast<i64>(error_errno(result.error));
    }

    bool tty_port::queue(span<const u8> data) {
        if (data.size() > sizeof _tx - _tx_length)
            return false;

        for (usz index = 0; index < data.size(); ++index) {
            _tx[_tx_length + index] = data.data()[index];
        }

        _tx_length += data.size();

        return true;
    }

    error_t tty_port::write(void* context, span<const u8> data) {
        auto& port = *static_cast<tty_port*>(context);

        if (!port._tty)
            return error_t::enodev;

        // The control path cannot park: queue here, the session loop flushes.
        return port.queue(data) ? error_t::enone : error_t::eagain;
    }

    core::task<i32> tty_port::flush(void* context, core::cltoken token) {
        auto& port = *static_cast<tty_port*>(context);

        if (!port._tty || port._tx_length == 0)
            co_return 0;

        auto contract = port._tty->as_writable();
        if (!contract)
            co_return -EBADF;

        fs::buffer chunk{};

        chunk.data   = port._tx;
        chunk.length = static_cast<u32>(port._tx_length);

        const auto result = co_await contract->writev(span<const fs::buffer>(&chunk, 1),
                                                      fs::offset_current, token, false);

        if (!result)
            co_return static_cast<i32>(error_errno(result.error));

        const i64 written = result.value;
        if (written <= 0)
            co_return written < 0 ? static_cast<i32>(written) : -EIO;

        const usz moved = static_cast<usz>(written) < port._tx_length
                              ? static_cast<usz>(written)
                              : port._tx_length;

        for (usz index = moved; index < port._tx_length; ++index) {
            port._tx[index - moved] = port._tx[index];
        }

        port._tx_length -= moved;

        co_return static_cast<i32>(moved);
    }
} // namespace astia::ppp
