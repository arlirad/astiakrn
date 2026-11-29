#include "../../io/aio/handler.hpp"
#include "../../ipc/unix_socket.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        constexpr u32 protocol_tcp = 6;
        constexpr u32 protocol_udp = 17;

        /// getaddrinfo fills ai_protocol, so accept the protocol that belongs
        /// to the requested socket type and reject a mismatched one.
        bool protocol_matches(u32 type, u32 protocol) {
            if (protocol == 0)
                return true;

            if (type == SOCK_STREAM)
                return protocol == protocol_tcp;

            if (type == SOCK_DGRAM)
                return protocol == protocol_udp;

            return false;
        }
    } // namespace

    struct socket : handler<socket, opcode::socket> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             astia_sqe                         sqe,
                                             core::cltoken token) noexcept {
            if (!protocol_matches(sqe.op_flags, sqe.aux))
                co_return -EPROTONOSUPPORT;

            proc::process* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            const u16 family = static_cast<u16>(sqe.fd);

            mm::shptr<fs::socketer> factory = fs::find_socketer(family, sqe.op_flags);
            if (!factory)
                co_return -EAFNOSUPPORT;

            auto created = co_await factory->create(token);

            // Release the module reference as soon as create() has returned;
            // an unload waiting on this handle can then unmap the image while
            // the descriptor installation below runs in the kernel.
            factory = {};

            if (!created)
                co_return static_cast<i32>(error_errno(created.error));

            auto handle = mm::share<fs::open_file>(created.value, ASTIA_AIO_O_RDWR);
            if (!handle)
                co_return -ENOMEM;

            const auto installed = current->allocate_descriptor(handle);

            co_return installed ? installed.value.value : -EMFILE;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor socket_descriptor = socket::descriptor;
} // namespace astia::io::aio::operations
