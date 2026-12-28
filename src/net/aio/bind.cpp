#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct bind_view : op_view {
        using op_view::op_view;
    };

    struct bind : handler<bind, opcode::bind, bind_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               bind_view view, [[maybe_unused]] core::cltoken token) noexcept {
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

                const long permission = unix_bind_permission(current, socket_path);
                if (permission < 0)
                    co_return static_cast<i32>(permission);
            }

            if (auto* sock = dgram_for(handle))
                co_return static_cast<i32>(sock->bind(a, socket_path));

            if (auto* sock = stream_for(handle))
                co_return static_cast<i32>(sock->bind(a, socket_path));

            co_return -EOPNOTSUPP;
        }
    };

    extern const operation_descriptor bind_descriptor = bind::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(bind);
} // namespace astia::io::aio::operations
