#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct getsockname : handler<getsockname, opcode::getsockname> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            auto handle = file_for(sqe.fd);
            if (!handle)
                co_return -EBADF;

            const auto address = memory::user_ptr<astia_sockaddr>(sqe.address).validate();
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

            if (!memory::copy_out_for(proc::current_process(), address.value.bytes(),
                                      &result))
                co_return -EFAULT;

            co_return 0;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor getsockname_descriptor = getsockname::descriptor;
} // namespace astia::io::aio::operations
