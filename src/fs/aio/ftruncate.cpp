#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct ftruncate_view : op_view {
        using op_view::op_view;

        u64 size() const {
            return offset();
        }
    };

    struct ftruncate : handler<ftruncate, opcode::ftruncate, ftruncate_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               ftruncate_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const long reject = handle->truncate_error();
            if (reject != 0)
                co_return static_cast<i32>(reject);

            if ((handle->flags() & fs::open_file_access_mask) == 0)
                co_return -EBADF;

            const u64 limit =
                handle->mode().is_regular() ? file_size_limit_for(current) : ~u64{0};

            if (view.size() > limit)
                co_return -EFBIG;

            auto result = co_await handle->truncate(view.size());

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    extern const operation_descriptor ftruncate_descriptor = ftruncate::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(ftruncate);
} // namespace astia::io::aio::operations
