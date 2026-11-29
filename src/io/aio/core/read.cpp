#include "common.hpp"

namespace astia::io::aio::operations {
    struct read : handler<read, opcode::read> {
        static core::task<aio_result> invoke(ring::ring_slot& slot, astia_rings* ring,
                                             astia_sqe     sqe,
                                             core::cltoken token) noexcept {
            // A single pinned operation is bounded by the scatter list it can
            // hold.  Userspace may ask for a much larger buffer (OpenSSH reads
            // 256 KiB), and a fragmented CoW mapping turns that into more
            // pieces than the list allows.  A short read is legal, so cap the
            // request and let the caller loop.
            constexpr u32 max_read_bytes = 64 * 1024;

            if (sqe.length > max_read_bytes)
                sqe.length = max_read_bytes;

            auto io = dispatch::prepare_file_io(slot, ring, sqe,
                                                ::astia::io::direction::input, false);
            if (!io)
                co_return io.error;

            if (io.value.bytes == 0)
                co_return 0;

            auto result =
                co_await io.value.handle->readv(io.value.view(), sqe.offset, token);
            if (!result)
                co_return result.error;

            co_return static_cast<i64>(result.value);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor read_descriptor = read::descriptor;
} // namespace astia::io::aio::operations
