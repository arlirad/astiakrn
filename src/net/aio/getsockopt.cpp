#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct getsockopt_view : op_view {
        using op_view::op_view;
    };

    struct getsockopt : handler<getsockopt, opcode::getsockopt, getsockopt_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               getsockopt_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto handle = file_for(view.fd());
            if (!handle)
                co_return -EBADF;

            auto length = memory::user_ptr<u32>(view.offset()).validate();

            if (!length || !memory::user_span_writable_ok_for(proc::current_process(),
                                                              length.value.bytes()))
                co_return -EFAULT;

            u32 capacity = 0;

            if (!memory::copy_in(&capacity, length.value.bytes()))
                co_return -EFAULT;

            if (capacity > max_operation_bytes)
                co_return -EINVAL;

            auto storage = mm::heap::alloc(capacity == 0 ? 1 : capacity);
            if (!storage)
                co_return -ENOMEM;

            u32  actual = capacity;
            long rc     = -ENOTSOCK;

            if (auto* socket = dgram_for(handle))
                rc = socket->getsockopt(view.op_flags(), view.aux(),
                                        span<u8>(storage.value, capacity), actual);
            else if (auto* socket = stream_for(handle))
                rc = socket->getsockopt(view.op_flags(), view.aux(),
                                        span<u8>(storage.value, capacity), actual);

            if (rc < 0) {
                mm::heap::free(storage.value);

                co_return static_cast<i32>(rc);
            }

            const u32 result_length = capacity < actual ? capacity : actual;

            const bool copied =
                memory::copy_out_for(proc::current_process(),
                                     span<u8>::bytes(view.address(), result_length),
                                     storage.value) &&
                memory::copy_out_for(proc::current_process(), length.value.bytes(),
                                     &actual);

            mm::heap::free(storage.value);

            if (!copied)
                co_return -EFAULT;

            co_return 0;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor getsockopt_descriptor = getsockopt::descriptor;
} // namespace astia::io::aio::operations
