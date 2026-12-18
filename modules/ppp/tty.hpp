#pragma once

#include <astia/fs/file.hpp>
#include <astia/mm/shptr.hpp>

#include "hdlc.hpp"
#include "serial.hpp"

namespace astia::ppp {
    /// A serial port backed by an open tty: raw line discipline, parking
    /// reads and a small transmit queue that the session loop flushes.
    class tty_port {
        public:
        static constexpr usz tx_capacity = 2 * (6 + default_mru) + 2;

        tty_port() = default;

        tty_port(const tty_port&)            = delete;
        tty_port& operator=(const tty_port&) = delete;

        /// Take `tty` and switch it to raw mode (no echo, no canonical input,
        /// no translation).  False when it is not a usable terminal.
        core::task<bool> attach(mm::shptr<fs::file> tty, core::cltoken token);

        void detach();

        bool attached() const;

        /// Fill `value` with this port's callbacks.
        void bind(serial& value);

        // Backend entry points for `serial`.
        static core::task<i64> read(void* context, span<u8> buffer, core::cltoken token);
        static error_t         write(void* context, span<const u8> data);
        static core::task<i32> flush(void* context, core::cltoken token);

        private:
        bool queue(span<const u8> data);

        mm::shptr<fs::file> _tty{};
        u8                  _tx[tx_capacity]{};
        usz                 _tx_length = 0;
    };
} // namespace astia::ppp
