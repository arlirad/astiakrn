#include <astia/log.hpp>

#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        /// Diagnostic for #1143: read-op entry/exit, so a detached OP_READ
        /// that never reaches the TCP wait is distinguishable from one
        /// parked in it.  `res` is -1 on failure.  Capped, and diagnostic
        /// only - not for main.
        constexpr u32 read_diag_limit = 400;
        u32           read_diag_count;

        void read_diag(const char* what, i32 fd, u32 length, i64 result) {
            if (read_diag_count >= read_diag_limit)
                return;

            ++read_diag_count;

            astia::log::info("READDIAG %s fd=%d len=%u res=%d", what, fd, length,
                             static_cast<i32>(result));
        }
    } // namespace

    struct read_view : op_view {
        using op_view::op_view;
    };

    struct read : handler<read, opcode::read, read_view> {
        static core::task<aio_result> invoke(ring::ring_slot& slot, astia_rings* ring,
                                             read_view     view,
                                             core::cltoken token) noexcept {
            auto io = dispatch::prepare_file_io(slot, ring, view.raw,
                                                ::astia::io::direction::input, false);
            if (!io)
                co_return io.error;

            if (io.value.bytes == 0)
                co_return 0;

            read_diag("enter", view.fd(), io.value.bytes, 0);

            auto result =
                co_await io.value.handle->readv(io.value.view(), view.offset(), token);
            if (!result) {
                read_diag("fail", view.fd(), io.value.bytes, -1);

                co_return result.error;
            }

            read_diag("done", view.fd(), io.value.bytes, static_cast<i64>(result.value));

            co_return static_cast<i64>(result.value);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor read_descriptor = read::descriptor;
} // namespace astia::io::aio::operations
