#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct setsockopt_view : op_view {
        using op_view::op_view;
    };

    struct setsockopt : handler<setsockopt, opcode::setsockopt, setsockopt_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               setsockopt_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            auto* dgram  = dgram_for(handle);
            auto* stream = stream_for(handle);

            if (dgram == nullptr && stream == nullptr)
                co_return -ENOTSOCK;

            if (view.length() == 0 || view.length() > max_operation_bytes)
                co_return -EINVAL;

            auto bytes =
                memory::user_ptr<u8>(view.address()).validate_for(current, view.length());
            if (!bytes)
                co_return -EFAULT;

            auto storage = mm::heap::alloc(view.length());
            if (!storage)
                co_return -ENOMEM;

            if (!memory::copy_in(current, storage.value,
                                 bytes.value.bytes(view.length()))) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            const span<const u8> value(storage.value, view.length());

            const long result =
                dgram != nullptr ? dgram->setsockopt(view.op_flags(), view.aux(), value)
                                 : stream->setsockopt(view.op_flags(), view.aux(), value);

            mm::heap::free(storage.value);

            co_return static_cast<i32>(result);
        }
    };

    extern const operation_descriptor setsockopt_descriptor = setsockopt::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(setsockopt);
} // namespace astia::io::aio::operations
