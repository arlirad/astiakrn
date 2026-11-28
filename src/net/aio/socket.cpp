#include "../../io/aio/handler.hpp"
#include "../../ipc/unix_socket.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct socket : handler<socket, opcode::socket> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             astia_sqe                         sqe,
                                             core::cltoken token) noexcept {
            if (sqe.aux != 0)
                co_return -EAFNOSUPPORT;

            proc::process* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            const u16 family = static_cast<u16>(sqe.fd);
            if (family == AF_UNIX) {
                mm::shptr<fs::open_file> handle;

                const long rc = fs::create_unix_socket(handle, sqe.op_flags);
                if (rc < 0)
                    co_return static_cast<i32>(rc);

                const auto installed = current->allocate_descriptor(handle);

                co_return installed ? installed.value.value : -EMFILE;
            }

            fs::socketer* factory = fs::find_socketer(family, sqe.op_flags);
            if (factory == nullptr)
                co_return -EAFNOSUPPORT;

            auto created = co_await factory->create(token);
            if (!created)
                co_return static_cast<i32>(error_errno(created.error));

            auto handle = mm::share<fs::open_file>(created.value, 0);
            if (!handle)
                co_return -ENOMEM;

            const auto installed = current->allocate_descriptor(handle);

            co_return installed ? installed.value.value : -EMFILE;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor socket_descriptor = socket::descriptor;
} // namespace astia::io::aio::operations
