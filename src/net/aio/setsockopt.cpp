#include <astia/mm/heap.hpp>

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

            auto bytes = memory::user_ptr<u8>(sqe.address).validate(sqe.length);
            if (!bytes)
                co_return -EFAULT;

            auto storage = mm::heap::alloc(sqe.length);
            if (!storage)
                co_return -ENOMEM;

            if (!memory::copy_in(storage.value, bytes.value.bytes(sqe.length))) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            const span<const u8> value(storage.value, sqe.length);

            const long result = dgram != nullptr
                                    ? dgram->setsockopt(sqe.op_flags, sqe.aux, value)
                                    : stream->setsockopt(sqe.op_flags, sqe.aux, value);

            mm::heap::free(storage.value);

            co_return static_cast<i32>(result);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor setsockopt_descriptor = setsockopt::descriptor;
} // namespace astia::io::aio::operations
