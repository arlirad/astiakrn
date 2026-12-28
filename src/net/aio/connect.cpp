#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct connect_view : op_view {
        using op_view::op_view;
    };

    struct connect : handler<connect, opcode::connect, connect_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               connect_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const auto address =
                memory::user_ptr<astia_sockaddr>(view.address()).validate_for(current);
            if (!address)
                co_return -EFAULT;

            astia_sockaddr a{};

            if (!memory::copy_in(current, &a, address.value.bytes()))
                co_return -EFAULT;

            char socket_path[fs::path_max]{};

            if (a.family == AF_UNIX) {
                long path_rc =
                    resolve_unix_path(current, a, socket_path, sizeof socket_path);
                if (path_rc < 0)
                    co_return static_cast<i32>(path_rc);

                const long permission = unix_connect_permission(current, socket_path);
                if (permission < 0)
                    co_return static_cast<i32>(permission);
            }

            if (auto* sock = dgram_for(handle)) {
                const auto result = co_await sock->connect_async(a, socket_path, token);
                if (!result)
                    co_return static_cast<i32>(error_errno(result.error));

                co_return static_cast<i32>(result.value);
            }

            if (auto* sock = stream_for(handle)) {
                const auto result = co_await sock->connect_async(a, socket_path, token);
                if (!result)
                    co_return static_cast<i32>(error_errno(result.error));

                co_return static_cast<i32>(result.value);
            }

            co_return -EOPNOTSUPP;
        }
    };

    extern const operation_descriptor connect_descriptor = connect::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(connect);
} // namespace astia::io::aio::operations
