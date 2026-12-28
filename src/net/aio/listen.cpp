#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct listen_view : op_view {
        using op_view::op_view;
    };

    struct listen : handler<listen, opcode::listen, listen_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               listen_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            auto* socket = stream_for(handle);

            co_return static_cast<i32>(socket == nullptr ? -EOPNOTSUPP
                                                         : socket->listen(view.aux()));
        }
    };

    extern const operation_descriptor listen_descriptor = listen::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(listen);
} // namespace astia::io::aio::operations
