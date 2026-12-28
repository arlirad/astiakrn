#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct getsockname_view : op_view {
        using op_view::op_view;
    };

    struct getsockname : handler<getsockname, opcode::getsockname, getsockname_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               getsockname_view view, [[maybe_unused]] core::cltoken token) noexcept {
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

            astia_sockaddr result{};

            long rc = -EOPNOTSUPP;

            if (auto* sock = dgram_for(handle))
                rc = sock->local_address(result);
            else if (auto* sock = stream_for(handle))
                rc = sock->local_address(result);

            if (rc < 0)
                co_return static_cast<i32>(rc);

            if (!memory::copy_out_for(current, address.value.bytes(), &result))
                co_return -EFAULT;

            co_return 0;
        }
    };

    extern const operation_descriptor getsockname_descriptor = getsockname::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(getsockname);
} // namespace astia::io::aio::operations
