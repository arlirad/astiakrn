#pragma once

#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/error.hpp>
#include <astia/span.hpp>

namespace astia::ppp {
    /// The byte-stream port a PPP link runs over (a serial tty).
    ///
    /// The backend owns the device: reads park until bytes arrive or the
    /// token is cancelled, writes are synchronous and may report eagain when
    /// the port cannot accept the frame right now (the control protocols
    /// retransmit).
    class serial {
        public:
        using read_fn  = core::task<i64> (*)(void* context, span<u8> buffer,
                                            core::cltoken token);
        using write_fn = error_t (*)(void* context, span<const u8> data);

        void set_port(read_fn read, write_fn write, void* context) {
            _read    = read;
            _write   = write;
            _context = context;
        }

        bool attached() const {
            return _read != nullptr && _write != nullptr;
        }

        /// One parking read: the byte count, -EAGAIN when a timeout token
        /// expired first, or a negative errno.
        core::task<i64> read(span<u8> buffer, core::cltoken token) {
            if (_read == nullptr)
                co_return -ENODEV;

            const auto result = co_await _read(_context, buffer, token);

            co_return result ? result.value : static_cast<i64>(error_errno(result.error));
        }

        /// Write one frame; the backend consumes all of it or reports why.
        error_t write(span<const u8> data) {
            if (_write == nullptr)
                return error_t::enodev;

            return _write(_context, data);
        }

        private:
        read_fn  _read    = nullptr;
        write_fn _write   = nullptr;
        void*    _context = nullptr;
    };
} // namespace astia::ppp
