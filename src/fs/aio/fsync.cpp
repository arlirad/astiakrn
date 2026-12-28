#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct fsync_view : op_view {
        using op_view::op_view;
    };

    struct fsync : handler<fsync, opcode::fsync, fsync_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               fsync_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const auto mode = handle->mode();

            if (!mode.is_regular() && !mode.is_block_device())
                co_return -EINVAL;

            co_return static_cast<i32>(handle->sync());
        }
    };

    extern const operation_descriptor fsync_descriptor = fsync::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(fsync);
} // namespace astia::io::aio::operations
