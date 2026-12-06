#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct shutdown_view : op_view {
        using op_view::op_view;
    };

    struct shutdown : handler<shutdown, opcode::shutdown, shutdown_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               shutdown_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto handle = file_for(view.fd());
            if (!handle)
                co_return -EBADF;

            auto* socket = stream_for(handle);

            co_return static_cast<i32>(
                socket == nullptr ? -EOPNOTSUPP : socket->shutdown(view.op_flags()));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor shutdown_descriptor = shutdown::descriptor;
} // namespace astia::io::aio::operations
