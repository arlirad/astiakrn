#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct setsockopt : handler<setsockopt, opcode::setsockopt> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            auto handle = file_for(sqe.fd);
            if (!handle)
                co_return -EBADF;

            auto* dgram  = dgram_for(handle);
            auto* stream = stream_for(handle);

            if (dgram == nullptr && stream == nullptr)
                co_return -ENOTSOCK;

            if (sqe.length == 0 || sqe.length > max_operation_bytes)
                co_return -EINVAL;

            /* No backend accepts an option wider than one word yet.  Validate
             * the caller's buffer so a bad pointer still reports EFAULT, then
             * answer ENOPROTOOPT instead of EINVAL for a well-formed option. */
            if (sqe.length != sizeof(u32)) {
                auto bytes = memory::user_ptr<u8>(sqe.address).validate(sqe.length);
                if (!bytes)
                    co_return -EFAULT;

                co_return -ENOPROTOOPT;
            }

            auto address = memory::user_ptr<u32>(sqe.address).validate();
            if (!address)
                co_return -EFAULT;

            u32 setting = 0;

            if (!memory::copy_in(&setting, address.value.bytes()))
                co_return -EFAULT;

            if (dgram != nullptr)
                co_return static_cast<i32>(
                    dgram->setsockopt(sqe.op_flags, sqe.aux, setting));

            co_return static_cast<i32>(
                stream->setsockopt(sqe.op_flags, sqe.aux, setting));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor setsockopt_descriptor = setsockopt::descriptor;
} // namespace astia::io::aio::operations
