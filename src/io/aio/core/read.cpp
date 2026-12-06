#include "common.hpp"

namespace astia::io::aio::operations {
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

            auto result =
                co_await io.value.handle->readv(io.value.view(), view.offset(), token);
            if (!result)
                co_return result.error;

            co_return static_cast<i64>(result.value);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor read_descriptor = read::descriptor;
} // namespace astia::io::aio::operations
