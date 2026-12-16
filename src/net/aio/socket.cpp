#include "../../io/aio/handler.hpp"
#include "../../ipc/unix_socket.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        constexpr u32 protocol_tcp = 6;
        constexpr u32 protocol_udp = 17;

        // socket(2) packs flags into the type word, exactly like Linux: the
        // low nibble is the type, the rest asks for close-on-exec and
        // non-blocking descriptors.  libc's sys/socket.h advertises both, so
        // a caller may pass SOCK_STREAM | SOCK_CLOEXEC.
        constexpr u32 socket_type_mask = 0x0f;
        constexpr u32 socket_nonblock  = 0x0800;
        constexpr u32 socket_cloexec   = 0x80000;

        /// getaddrinfo fills ai_protocol, so accept the protocol that belongs
        /// to the requested socket type and reject a mismatched one.
        bool protocol_matches(u32 type, u32 protocol) {
            if (protocol == 0)
                return true;

            // A raw socket names the IP protocol it speaks; every value is
            // valid there and the raw factory decides what to support.
            if (type == SOCK_RAW)
                return true;

            if (type == SOCK_STREAM)
                return protocol == protocol_tcp;

            if (type == SOCK_DGRAM)
                return protocol == protocol_udp;

            return false;
        }
    } // namespace

    struct socket_view : op_view {
        using op_view::op_view;
    };

    struct socket : handler<socket, opcode::socket, socket_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             socket_view                       view,
                                             core::cltoken token) noexcept {
            const u32  flags    = static_cast<u32>(view.op_flags());
            const u32  type     = flags & socket_type_mask;
            const bool nonblock = (flags & socket_nonblock) != 0;
            const bool cloexec  = (flags & socket_cloexec) != 0;

            if (!protocol_matches(type, view.aux()))
                co_return -EPROTONOSUPPORT;

            proc::process* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            const u16 family = static_cast<u16>(view.fd());

            mm::shptr<fs::socketer> factory = fs::find_socketer(family, type);
            if (!factory)
                co_return -EAFNOSUPPORT;

            auto created = co_await factory->create(view.aux(), token);

            // Release the module reference as soon as create() has returned;
            // an unload waiting on this handle can then unmap the image while
            // the descriptor installation below runs in the kernel.
            factory = {};

            if (!created)
                co_return static_cast<i32>(error_errno(created.error));

            const u32 status = static_cast<u32>(ASTIA_AIO_O_RDWR) |
                               (nonblock ? static_cast<u32>(ASTIA_AIO_O_NONBLOCK) : 0u);

            auto handle = mm::share<fs::open_file>(created.value, status);
            if (!handle)
                co_return -ENOMEM;

            const u32 descriptor_flags =
                cloexec ? static_cast<u32>(ASTIA_FD_CLOEXEC) : 0u;

            const auto installed = current->allocate_descriptor(handle, descriptor_flags);

            co_return installed ? installed.value.value : -EMFILE;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor socket_descriptor = socket::descriptor;
} // namespace astia::io::aio::operations
