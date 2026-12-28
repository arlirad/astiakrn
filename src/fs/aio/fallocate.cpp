#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct fallocate_view : op_view {
        using op_view::op_view;

        u64 offset_bytes() const {
            return offset();
        }

        /// The length travels as a raw byte count in the address field.
        u64 length_bytes() const {
            return address();
        }

        u32 mode() const {
            return aux();
        }
    };

    struct fallocate : handler<fallocate, opcode::fallocate, fallocate_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               fallocate_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const long reject = handle->truncate_error();
            if (reject != 0)
                co_return static_cast<i32>(reject);

            if (view.length_bytes() > ~u64{0} - view.offset_bytes())
                co_return -EINVAL;

            auto result = co_await handle->fallocate(view.offset_bytes(),
                                                     view.length_bytes(), view.mode());

            co_return result ? static_cast<i32>(result.value)
                             : static_cast<i32>(error_errno(result.error));
        }
    };

    extern const operation_descriptor fallocate_descriptor = fallocate::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(fallocate);
} // namespace astia::io::aio::operations
