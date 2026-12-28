#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct sendto_view : op_view {
        using op_view::op_view;
    };

    struct sendto : handler<sendto, opcode::sendto, sendto_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             sendto_view                       view,
                                             core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            mm::shptr<fs::open_file> handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const auto address =
                memory::user_ptr<astia_sockaddr>(view.offset()).validate_for(current);

            if (!memory::user_span_ok_for(
                    current, span<u8>::bytes(view.address(), view.length())) ||
                !address)
                co_return -EFAULT;

            if (view.length() > max_operation_bytes)
                co_return -EINVAL;

            astia_sockaddr a{};

            if (!memory::copy_in(current, &a, address.value.bytes()))
                co_return -EFAULT;

            if (a.family == AF_UNIX) {
                char socket_path[fs::path_max]{};
                long path_rc =
                    resolve_unix_path(current, a, socket_path, sizeof socket_path);
                if (path_rc < 0)
                    co_return static_cast<i32>(path_rc);

                if (!socket_node_writable(current, socket_path))
                    co_return -EACCES;
            }

            auto* socket = dgram_for(handle);
            if (socket == nullptr)
                co_return -EOPNOTSUPP;

            auto storage = mm::heap::alloc(view.length() == 0 ? 1 : view.length());
            if (!storage)
                co_return -ENOMEM;

            span<u8> kernel(storage.value, view.length());

            if (view.length() != 0 &&
                !memory::copy_in(current, kernel.data(),
                                 span<u8>::bytes(view.address(), view.length()))) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            const auto result = co_await socket->sendto(
                kernel, a, token,
                (handle->flags() &
                 static_cast<u32>(fs::open_file_status_flags::nonblock)) != 0);

            mm::heap::free(storage.value);

            if (!result)
                co_return static_cast<i32>(error_errno(result.error));

            co_return static_cast<i32>(result.value);
        }
    };

    extern const operation_descriptor sendto_descriptor = sendto::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(sendto);
} // namespace astia::io::aio::operations
