#include "common.hpp"

namespace astia::io::aio::operations {
    struct readv_view : op_view {
        using op_view::op_view;
    };

    struct readv : handler<readv, opcode::readv, readv_view> {
        static core::task<aio_result> invoke(ring::ring_slot& slot, astia_rings* ring,
                                             readv_view    view,
                                             core::cltoken token) noexcept {
            auto io = dispatch::prepare_file_io(slot, ring, view.raw,
                                                ::astia::io::direction::input, true);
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
    extern const operation_descriptor readv_descriptor = readv::descriptor;
} // namespace astia::io::aio::operations
